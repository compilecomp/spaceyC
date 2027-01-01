#define _POSIX_C_SOURCE 200809L

#include "instruction.h"

#include "target.h"

#include "scstd/file.h"
#include "scstd/memory.h"

#include <stdckdint.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h> /* readlink(2) */

/*
 * Canonical per function instruction spool (design sections 3.1,
 * 3.7, 4.9, 5.1; milestone M5).
 *
 * REPRESENTATION:
 *   - The spool is one temporary file created by sc_file_open_temp
 *     in the caller provided directory with the recognizable prefix
 *     "scspool" (design 4.9: crash leftovers must be identifiable
 *     and owned by this compilation). The on disk layout is the
 *     fixed 32 byte SC_SpoolHeader followed by fixed 88 byte
 *     SC_Instruction records, so record i lives at byte offset 32 +
 *     i * 88 and every offset is one checked multiply and add on
 *     uint64_t (design 5.1: spool offsets use checked 64 bit file
 *     offsets).
 *   - sc_file_open_temp does not return the generated name. The
 *     name is recovered once, at creation, through /proc/self/fd
 *     readlink(2), the mechanism src/compiler.c and
 *     tests/scstd/file_test.c established; the recovered bytes live
 *     in the borrowed scratch arena for the spool lifetime and are
 *     the only copy. Reconstruction from the pid and attempt
 *     counter would be ambiguous when a crashed leftover forced a
 *     later attempt; the kernel link target is authoritative.
 *     The recovered name is never swept here, unlike the compiler
 *     output path, because any number of spools may be live at
 *     once and a sweep of this process's candidates could unlink
 *     another live spool's file; that is also why the readlink
 *     failure path in sc_spool_create closes without unlinking
 *     (the name is unknowable there and no sweep may substitute).
 *     When recovery fails the spool refuses to create (SC_IO_ERROR).
 *     The arena failure path between open and recovery unlinks
 *     through a failure path stack window before closing (the
 *     descriptor is still open, so the authoritative recovery still
 *     works there; W5-R3 MINOR-3 closed the former leak).
 *   - Appends are buffered in one reusable 8192 byte scratch arena
 *     buffer (design 4.9: the buffer size is an I/O tuning choice,
 *     not a memory ceiling). The buffer is flushed when the next
 *     record would not fit, before every read and rewrite, and at
 *     finalize. sc_file_write retries partial writes and EINTR
 *     itself (scstd/file_posix.c), so a flush is one call; on any
 *     write error the spool is poisoned: every later file touching
 *     operation returns SC_IO_ERROR (design 4.9: a partial
 *     mutation aborts the compilation, the spool is never used
 *     again in a potentially inconsistent state).
 *   - The record count lives in memory and is the authority for
 *     sc_spool_count and index checks. The on disk header count is
 *     written as zero at creation and as the final count at
 *     finalize (fewer writes: creation and finalize only). Reads
 *     validate the header before every record access (design 5.1)
 *     by checking format version, record size, target
 *     fingerprint, and function identity against the in memory
 *     header (the identity check detects a tampered or swapped
 *     header; two spools of one compilation differ exactly there,
 *     W5-R3 MINOR-4); the on disk record count is additionally
 *     compared after finalize, when it is authoritative (pre
 *     finalize it is zero by design).
 *
 * OPERAND FORMAT INVARIANTS (spool format rules, not architecture
 * facts; the M5 emitter produces only base only and RIP relative
 * memory forms, and every immediate it emits is the operation
 * width's own bit pattern):
 *   - A memory operand with a nonzero symbol id requires
 *     SC_OPERAND_MEM_RIP. The writer renders the relocation only
 *     in the RIP form (src/assembly.c), so a symbol anywhere else
 *     would be silently dropped at render time (W5-R3 MOD-1). The
 *     M5 emitter never produces the rejected form.
 *   - An index register requires a base and a scale requires an
 *     index. The writer has no rendering for index without base
 *     ("[+rax*8]") and silently drops a scale without index
 *     (W5-R3 MOD-2).
 *   - An immediate value must be representable at the operand
 *     width: the stored 64 bit pattern is the width's bit pattern
 *     in zero extended form (how unsigned folded constants are
 *     stored) or in sign extended form (signed constants; the
 *     two's complement truncation preserves the value). Any other
 *     pattern would be silently truncated by the writer
 *     (W5-R3 MOD-6).
 *
 * FUNCTION IDENTITY TRANSPORT (contract resolution, documented for
 * the review board): instruction.h exposes no accessor for the
 * spool header, so the assembly writer, which receives only the
 * frozen sc_spool_read interface, has no other channel to the
 * header's function_identity. Resolution: the spool stamps every
 * appended SC_OP_FUNCTION_BEGIN record with the identity it was
 * created with, aux carrying the low 32 bits and reserved the high
 * 32 bits; caller supplied aux and reserved on FUNCTION_BEGIN are
 * ignored and not validated. This is the one record kind whose
 * reserved field is nonzero in format version 1; every other kind
 * must append flags == 0 and reserved == 0. The writer reads record
 * 0, requires FUNCTION_BEGIN, and renders labels from the identity
 * (.Lsc_fn_<identity> and .Lsc_<identity>_<label>, design 3.7 with
 * the identity standing for the function name in M5).
 *
 * STRUCTURAL RECORD RULES (enforced, documented):
 *   - Opcode 0 and undefined structural ids 6..255 are rejected.
 *   - Structural records carry no operands: operand_count must be
 *     0 (design 5.1: structural records never encode arithmetic).
 *   - FUNCTION_BEGIN at most once and only as the first appended
 *     record; FUNCTION_END at most once, only after BEGIN; nothing
 *     may be appended after FUNCTION_END (the spool is one
 *     function; the writer requires the delimiters to bracket it).
 *   - Label definitions may arrive through sc_spool_label_here or
 *     by appending an SC_OP_LABEL record (the header says
 *     structural records are appended through sc_spool_append and
 *     that a label is defined exactly once by sc_spool_label_here;
 *     both paths share one implementation and one definition
 *     table). A duplicate definition, and any definition attempt
 *     after finalize, fail with SC_CORRUPT_DATA. A spool is not
 *     required to contain FUNCTION_BEGIN; the writer is the
 *     component that requires it (it carries the identity).
 *   - Appending after finalize is rejected with
 *     SC_INVALID_ARGUMENT, except the label definition path, which
 *     keeps the SC_CORRUPT_DATA status pinned by the wave 5 brief.
 *   - Rewrites are the later optimizer passes' mechanism (M5 only
 *     appends and reads, but the frozen contract ships the call).
 *     Rewriting a slot whose current record is LABEL, BEGIN, or END
 *     is rejected, and so is rewriting any record INTO one of those
 *     three kinds: definition and delimiter bookkeeping would
 *     desynchronize from the stream. TOMBSTONE and
 *     SC_OP_FRAME_SIZE_PATCH slots are rewritable (M6 tombstones
 *     dead records in place and resolves the frame size patch).
 *     Label use counters are monotonic across rewrites; finalize
 *     only requires used implies defined, so a rewrite that
 *     re-references a label cannot break validation.
 *
 * SPILL SLOTS (design 5.5.5): one grow downward byte space below
 * the target frame base, plus one free list per width class
 * (1, 2, 4, 8; the free lists are the size class structure and the
 * reuse authority, no second bitmap). A fresh slot starts at the
 * current cursor rounded up to the class alignment and extends by
 * the class slot size; the stored byte offset is the distance from
 * the frame base to the slot's deepest byte, so the operand
 * displacement is simply -(offset) and is strictly negative (the
 * first 8 byte slot of the initial description sits at [base-8],
 * the classic frame layout of design 5.4; M6 installs the real
 * frame and may repack). Slot size and alignment come from the
 * target spill metadata (sc_target_spill_size,
 * sc_target_spill_alignment); a width the description does not
 * describe (zero or non power of two responses) spills in a
 * natural width sized, width aligned slot. All slots of one width
 * class are contiguous in the offset space while no other class
 * allocates between them; per class fixed base regions were
 * rejected because unbounded growth from fixed bases can overlap
 * (a correctness bug), while this single cursor scheme is
 * overlap free for any target metadata and keeps every issued
 * displacement stable. Counters: allocated counts every successful
 * alloc request, reused the subset served from a free list (so
 * fresh slots created are allocated minus reused), and peak the
 * maximum simultaneously live count, maintained on alloc and
 * release.
 *
 * MODULE BOUNDARY (design 3.2): owns the spool file, its buffered
 * append state, the label definition and use tables, and the spill
 * slot space of one function. Must not own: heap storage (none;
 * the spool object, the recovered path, the I/O buffer, and every
 * grown array live in the caller owned scratch arena, which must
 * outlive the spool; growth abandons the old array to the arena
 * and the driver's per function arena reset reclaims it), target
 * description data (borrowed through sc_spool_set_target),
 * diagnostics (statuses only; the driver diagnoses), and any
 * second copy of the instruction stream (design 15: whole function
 * instruction arrays are forbidden; the file is the only stream).
 *
 * Storage and lifetime notes: the spool object and all workspace
 * are borrowed arena memory; sc_spool_destroy closes and unlinks
 * the file and releases nothing else. No stdio, no malloc family,
 * no VLA, no recursion (every loop is bounded by a capacity or a
 * record count), and all narrowing conversions are explicit and
 * range checked.
 */

/* Layout assertions from the frozen header, restated here (design
 * 5.1: the assertions live with the record definition and this is
 * the implementation file of that definition; the text is the
 * header's text). */
static_assert(offsetof(SC_Operand, value) == 8,
              "SC_Operand union offset changed");
static_assert(sizeof(SC_Operand) == 24, "SC_Operand layout changed");
static_assert(offsetof(SC_Instruction, operands) == 16,
              "SC_Instruction operand offset changed");
static_assert(sizeof(SC_Instruction) == 88,
              "SC_Instruction layout changed");
/* On disk header: four uint32 fields then two uint64 fields, no
 * interior padding, and the record size the header promises is the
 * size this module writes. */
static_assert(offsetof(SC_SpoolHeader, function_identity) == 16,
              "SC_SpoolHeader identity offset changed");
static_assert(sizeof(SC_SpoolHeader) == 32, "SC_SpoolHeader size changed");

/* Recognizable prefix for spool owned temporary files (design
 * 4.9). */
#define SC_SPOOL_TEMP_PREFIX "scspool"

/* Append buffer size: an I/O tuning parameter (design 4.9), not a
 * memory ceiling. 8192 bytes hold 93 records of 88 bytes. */
#define SC_SPOOL_IO_BUFFER_BYTES ((size_t)8192u)

/* Recovery window for the /proc/self/fd readlink target; matches
 * the scstd file layer's path scratch bound. */
#define SC_SPOOL_PATH_MAX ((size_t)4096u)

/* Initial capacities for lazily grown arrays (checked doubling). */
#define SC_SPOOL_INITIAL_LABEL_CAPACITY ((size_t)16u)
#define SC_SPOOL_INITIAL_SLOT_CAPACITY ((size_t)16u)
#define SC_SPOOL_INITIAL_FREELIST_CAPACITY ((size_t)8u)

/* Width classes served by the spill slot space (initial scalar
 * profile: 1, 2, 4, 8 bytes). */
#define SC_SPOOL_SPILL_CLASS_COUNT 4u

/* One spill slot record. offset is the distance from the frame
 * base down to the slot's deepest byte (the displacement is
 * -(offset)); uint64 because the space grows by one slot per id
 * and ids are uint32 (the product stays far below INT64_MAX, so
 * negating the offset cannot overflow). width is the class the
 * slot was sized for. live is part of this canonical allocation
 * record (design 5.4), not a second bitmap: it makes release
 * idempotent while the free list stays the reuse authority. */
typedef struct {
    uint64_t offset;
    uint32_t width;
    uint8_t live;
} SC_SpoolSlot;

struct SC_Spool {
    SC_File file;             /* the temporary file; valid until destroy */
    SC_String temp_path;      /* recovered name, borrowed scratch bytes  */
    bool path_valid;          /* recovery succeeded; unlink is possible  */
    SC_Arena *scratch;        /* borrowed workspace, must outlive spool  */
    const SC_TargetDesc *target; /* borrowed, NULL until sc_spool_set_target */
    SC_SpoolHeader header;    /* in memory copy; count authoritative here */

    uint64_t record_count;    /* appended records, buffered ones included */
    bool begin_seen;
    bool end_seen;
    bool finalized;
    bool poisoned;            /* any file error latched here */

    uint8_t *io_buffer;       /* scratch; append accumulator              */
    size_t io_used;           /* bytes buffered; a multiple of 88         */

    uint32_t label_next;      /* next id to hand out; ids start at 1      */
    uint8_t *label_defined;   /* [id] definition flag, ids 0..cap-1       */
    uint32_t *label_uses;     /* [id] reference count, ids 0..cap-1       */
    size_t label_capacity;

    SC_SpoolSlot *slots;      /* slot ids are indices into this array     */
    size_t slot_count;
    size_t slot_capacity;
    uint64_t spill_cursor;    /* deepest byte issued so far               */
    uint32_t *free_ids[SC_SPOOL_SPILL_CLASS_COUNT];
    size_t free_count[SC_SPOOL_SPILL_CLASS_COUNT];
    size_t free_capacity[SC_SPOOL_SPILL_CLASS_COUNT];
    uint32_t spill_allocated; /* every successful alloc request           */
    uint32_t spill_reused;    /* subset served from a free list           */
    uint32_t spill_live;
    uint32_t spill_peak;

    uint64_t stat_appended;
    uint64_t stat_bytes;      /* every byte pushed through the file layer */
};

/* ---- small helpers ---------------------------------------------------- */

static SC_String sc_spool_cstr(const char *text)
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

/*
 * Record i byte offset: 32 + i * 88 as one checked multiply and
 * add (design 5.1). False only for an index whose byte range does
 * not fit uint64_t, which no real file reaches; callers report it
 * as an invalid index.
 */
static bool sc_spool_record_offset(uint64_t index, uint64_t *offset)
{
    uint64_t scaled;

    if (ckd_mul(&scaled, index, (uint64_t)sizeof(SC_Instruction))) {
        return false;
    }
    if (ckd_add(offset, scaled, (uint64_t)sizeof(SC_SpoolHeader))) {
        return false;
    }
    return true;
}

static void sc_spool_poison(SC_Spool *spool)
{
    spool->poisoned = true;
}

/*
 * Flushes buffered appends to the end of the file. sc_file_write
 * itself completes the whole transfer (partial writes and EINTR
 * retried inside scstd/file_posix.c), so a failure here means the
 * spool can no longer be trusted and is poisoned (design 4.9).
 */
static SC_Status sc_spool_flush(SC_Spool *spool)
{
    SC_Status status;

    if (spool->io_used == 0u) {
        return SC_OK;
    }
    status = sc_file_write(&spool->file, spool->io_buffer, spool->io_used,
                           NULL);
    if (status != SC_OK) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    /* io_used is a whole number of 88 byte records by construction. */
    spool->stat_bytes += (uint64_t)spool->io_used;
    spool->io_used = 0u;
    return SC_OK;
}

/*
 * Validates the on disk header against the in memory header before
 * a read (design 5.1: validate the header before every access).
 * Version, record size, fingerprint, and function identity must
 * always agree; the identity comparison detects a tampered or
 * swapped header (two spools of one compilation differ exactly
 * there; W5-R3 MINOR-4 closed the former gap). The on disk record
 * count is authoritative only after finalize (it is zero by
 * design before), so it is compared only then.
 */
static SC_Status sc_spool_validate_disk_header(SC_Spool *spool)
{
    SC_SpoolHeader disk;
    size_t got = 0u;
    SC_Status status;

    status = sc_file_pread(&spool->file, &disk, sizeof disk, 0u, &got);
    if (status != SC_OK) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    if (got != sizeof disk) {
        sc_spool_poison(spool);
        return SC_CORRUPT_DATA;
    }
    if (disk.format_version != spool->header.format_version ||
        disk.record_size != spool->header.record_size ||
        disk.target_fingerprint != spool->header.target_fingerprint ||
        disk.function_identity != spool->header.function_identity) {
        sc_spool_poison(spool);
        return SC_CORRUPT_DATA;
    }
    if (spool->finalized &&
        disk.record_count != spool->header.record_count) {
        sc_spool_poison(spool);
        return SC_CORRUPT_DATA;
    }
    return SC_OK;
}

/*
 * Recovers the open temporary file's path through /proc/self/fd
 * (the mechanism src/compiler.c established; sc_file_open_temp
 * does not return the generated name). The target bytes are not
 * NUL terminated; the spool keeps them as an SC_String because
 * sc_file_unlink takes a slice. False on any readlink failure or
 * when the name would not fit without truncation.
 */
static bool sc_spool_recover_path(const SC_File *file, char *buffer,
                                  size_t capacity, size_t *length)
{
    static const char proc_prefix[] = "/proc/self/fd/";
    char link_path[sizeof(proc_prefix) + 10u]; /* an fd is at most 10 digits */
    char digits[10];
    size_t used = 0u;
    size_t digit_count = 0u;
    size_t i;
    unsigned int value;
    ssize_t link_len;

    if (file == NULL || !file->valid || file->fd < 0) {
        return false;
    }
    value = (unsigned int)file->fd; /* checked nonnegative above */
    do {
        digits[digit_count] = (char)('0' + (int)(value % 10u));
        ++digit_count;
        value /= 10u;
    } while (value != 0u && digit_count < sizeof(digits));

    for (i = 0u; i + 1u < sizeof(proc_prefix) && used < sizeof(link_path);
         ++i) {
        link_path[used] = proc_prefix[i];
        ++used;
    }
    while (digit_count != 0u && used < sizeof(link_path)) {
        --digit_count;
        link_path[used] = digits[digit_count];
        ++used;
    }
    if (used + 1u > sizeof(link_path)) {
        return false;
    }
    link_path[used] = '\0';

    link_len = readlink(link_path, buffer, capacity);
    if (link_len <= 0 || (size_t)link_len >= capacity) {
        return false;
    }
    *length = (size_t)link_len;
    return true;
}

/*
 * Grows a label table pair to cover ids 0..required. Checked
 * doubling (ACS 20.5); the old arrays are abandoned to the
 * borrowed scratch arena and reclaimed by the driver's per
 * function reset. The new tail is zeroed so definitions and uses
 * start clean.
 */
static SC_Status sc_spool_grow_labels(SC_Spool *spool, size_t required)
{
    size_t capacity = spool->label_capacity;
    uint8_t *defined;
    uint32_t *uses;
    size_t defined_bytes;
    size_t uses_bytes;
    size_t i;

    while (capacity <= required) {
        if (capacity == 0u) {
            capacity = SC_SPOOL_INITIAL_LABEL_CAPACITY;
        } else if (ckd_mul(&capacity, capacity, 2u)) {
            return SC_OUT_OF_MEMORY;
        }
    }
    if (capacity == spool->label_capacity) {
        return SC_OK;
    }
    if (ckd_mul(&defined_bytes, capacity, sizeof(uint8_t)) ||
        ckd_mul(&uses_bytes, capacity, sizeof(uint32_t))) {
        return SC_OUT_OF_MEMORY;
    }
    defined = sc_arena_alloc(spool->scratch, defined_bytes, 1u);
    uses = sc_arena_alloc(spool->scratch, uses_bytes,
                          _Alignof(uint32_t));
    if (defined == NULL || uses == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    for (i = 0u; i < spool->label_capacity; ++i) {
        defined[i] = spool->label_defined[i];
        uses[i] = spool->label_uses[i];
    }
    for (i = spool->label_capacity; i < capacity; ++i) {
        defined[i] = 0u;
        uses[i] = 0u;
    }
    spool->label_defined = defined;
    spool->label_uses = uses;
    spool->label_capacity = capacity;
    return SC_OK;
}

/*
 * Grows the spill slot array to at least required capacity. Same
 * checked doubling discipline as the label tables.
 */
static SC_Status sc_spool_grow_slots(SC_Spool *spool, size_t required)
{
    size_t capacity = spool->slot_capacity;
    SC_SpoolSlot *slots;
    size_t bytes;
    size_t i;

    while (capacity < required) {
        if (capacity == 0u) {
            capacity = SC_SPOOL_INITIAL_SLOT_CAPACITY;
        } else if (ckd_mul(&capacity, capacity, 2u)) {
            return SC_OUT_OF_MEMORY;
        }
    }
    if (capacity == spool->slot_capacity) {
        return SC_OK;
    }
    if (ckd_mul(&bytes, capacity, sizeof(SC_SpoolSlot))) {
        return SC_OUT_OF_MEMORY;
    }
    slots = sc_arena_alloc(spool->scratch, bytes, _Alignof(SC_SpoolSlot));
    if (slots == NULL) {
        return SC_OUT_OF_MEMORY;
    }
    for (i = 0u; i < spool->slot_count; ++i) {
        slots[i] = spool->slots[i];
    }
    spool->slots = slots;
    spool->slot_capacity = capacity;
    return SC_OK;
}

/*
 * Pushes one slot id onto its width class free list. Growth failure
 * is fail safe and reported: the slot simply never returns to the
 * reuse pool (a memory cost, never a correctness cost).
 */
static SC_Status sc_spool_freelist_push(SC_Spool *spool, uint32_t cls,
                                        uint32_t slot_id)
{
    size_t capacity = spool->free_capacity[cls];
    uint32_t *ids;
    size_t bytes;
    size_t i;

    if (spool->free_count[cls] >= capacity) {
        while (capacity < spool->free_count[cls] + 1u) {
            if (capacity == 0u) {
                capacity = SC_SPOOL_INITIAL_FREELIST_CAPACITY;
            } else if (ckd_mul(&capacity, capacity, 2u)) {
                return SC_OUT_OF_MEMORY;
            }
        }
        if (ckd_mul(&bytes, capacity, sizeof(uint32_t))) {
            return SC_OUT_OF_MEMORY;
        }
        ids = sc_arena_alloc(spool->scratch, bytes, _Alignof(uint32_t));
        if (ids == NULL) {
            return SC_OUT_OF_MEMORY;
        }
        for (i = 0u; i < spool->free_count[cls]; ++i) {
            ids[i] = spool->free_ids[cls][i];
        }
        spool->free_ids[cls] = ids;
        spool->free_capacity[cls] = capacity;
    }
    spool->free_ids[cls][spool->free_count[cls]] = slot_id;
    ++spool->free_count[cls];
    return SC_OK;
}

static bool sc_spool_spill_class(uint8_t width, uint32_t *cls)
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

/* Slot size for a width class: the target's spill metadata, with a
 * natural width fallback for undescribed widths, and never smaller
 * than the value being spilled (a description bug cannot produce a
 * slot too small for its width). */
static uint64_t sc_spool_slot_size(const SC_Spool *spool, uint8_t width)
{
    uint8_t size = width;

    if (spool->target != NULL) {
        uint8_t described = sc_target_spill_size(spool->target, width);
        if (described != 0u && described > size) {
            size = described;
        }
    }
    return (uint64_t)size;
}

/* Slot alignment for a width class: the target's spill metadata;
 * zero or non power of two responses fall back to the width. */
static uint64_t sc_spool_slot_align(const SC_Spool *spool, uint8_t width)
{
    uint8_t align = width;

    if (spool->target != NULL) {
        uint8_t described = sc_target_spill_alignment(spool->target, width);
        if (described != 0u && (described & (uint8_t)(described - 1u)) == 0u) {
            align = described;
        }
    }
    return (uint64_t)align;
}

static bool sc_spool_width_valid(uint8_t width)
{
    return width == 1u || width == 2u || width == 4u || width == 8u;
}

/*
 * True when the resource id is one the bound description knows.
 * Id 0 is never valid (src/target.h). Validation runs only when a
 * description is bound; an unbound spool accepts records because
 * the driver binds the target before the first append and tests
 * may build spools without one (documented contract reading).
 */
static bool sc_spool_resource_known(const SC_Spool *spool, uint8_t id)
{
    uint16_t count;

    if (id == 0u) {
        return false;
    }
    if (spool->target == NULL) {
        return true;
    }
    count = sc_target_resource_count(spool->target);
    return (uint32_t)id <= (uint32_t)count;
}

/*
 * True when an immediate value is representable at the operand
 * width (the spool format invariant of the file header): the
 * stored 64 bit pattern must be the width's bit pattern in zero
 * extended form or in sign extended form, so truncating to the
 * width and re-extending (either way) reproduces the value. Every
 * other pattern would be silently truncated by the writer. The
 * expression engine stores unsigned folded constants zero
 * extended and signed constants sign extended
 * (src/expression_const.c), so the two accepted forms cover every
 * value the M5 emitter produces.
 */
static bool sc_spool_immediate_fits(uint64_t value, uint8_t width)
{
    uint64_t mask;
    uint64_t low;

    switch (width) {
    case 1u:
        mask = UINT64_C(0xFF);
        break;
    case 2u:
        mask = UINT64_C(0xFFFF);
        break;
    case 4u:
        mask = UINT64_C(0xFFFFFFFF);
        break;
    case 8u:
        return true; /* the full bit pattern is the value */
    default:
        return false; /* unreachable: widths are validated first */
    }
    if ((value & ~mask) == 0u) {
        return true; /* zero extended bit pattern */
    }
    /* Sign extended: the bits above the width are all ones and the
     * width's own sign bit is set, so the truncation is lossless.
     * (A value whose high bits are all ones but whose width sign
     * bit is clear loses those ones in the truncation and is
     * rejected, exactly like any partial pattern.) */
    low = value & mask;
    return (value & ~mask) == ~mask &&
           (low & (mask ^ (mask >> 1u))) != 0u;
}

/*
 * Validates the operand slots of one record (shared by append and
 * rewrite). Slots at or beyond operand_count are ignored entirely:
 * the record is copied verbatim, so caller scratch in unused slots
 * survives, but no rule ever reads it. Active slots must name a
 * real operand (kind NONE in an active slot is rejected), segment
 * overrides are rejected (0 in M5), and flags are only defined for
 * memory operands.
 */
static SC_Status sc_spool_validate_operands(const SC_Spool *spool,
                                            const SC_Instruction *record)
{
    uint8_t i;

    for (i = 0u; i < record->operand_count; ++i) {
        const SC_Operand *op = &record->operands[i];

        if (op->segment != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        switch (op->kind) {
        case SC_OPERAND_REGISTER:
            if (!sc_spool_width_valid(op->width)) {
                return SC_INVALID_ARGUMENT;
            }
            if (!sc_spool_resource_known(spool, op->reg)) {
                return SC_INVALID_ARGUMENT;
            }
            if (op->flags != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            break;
        case SC_OPERAND_IMMEDIATE:
            if (!sc_spool_width_valid(op->width)) {
                return SC_INVALID_ARGUMENT;
            }
            if (!sc_spool_immediate_fits(op->value.immediate,
                                         op->width)) {
                /* The writer would silently truncate the value
                 * (W5-R3 MOD-6); see sc_spool_immediate_fits. */
                return SC_INVALID_ARGUMENT;
            }
            if (op->flags != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            break;
        case SC_OPERAND_MEMORY:
            if (!sc_spool_width_valid(op->width)) {
                return SC_INVALID_ARGUMENT;
            }
            if (op->scale != 0u && op->scale != 1u && op->scale != 2u &&
                op->scale != 4u && op->scale != 8u) {
                return SC_INVALID_ARGUMENT;
            }
            /* Base and index are resource ids exactly like reg. A
             * RIP relative operand ignores them at render time
             * (instruction.h), but a nonzero id still names a
             * resource and must be known. */
            if (op->base != 0u && !sc_spool_resource_known(spool, op->base)) {
                return SC_INVALID_ARGUMENT;
            }
            if (op->index != 0u &&
                !sc_spool_resource_known(spool, op->index)) {
                return SC_INVALID_ARGUMENT;
            }
            if ((uint8_t)(op->flags & (uint8_t)~SC_OPERAND_MEM_RIP) != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            /* Format invariants (file header): an index requires a
             * base and a scale requires an index. The writer has no
             * rendering for index without base ("[+rax*8]") and
             * drops a scale without index (W5-R3 MOD-2). */
            if (op->index != 0u && op->base == 0u) {
                return SC_INVALID_ARGUMENT;
            }
            if (op->scale != 0u && op->index == 0u) {
                return SC_INVALID_ARGUMENT;
            }
            /* A symbol relocation rides only the RIP relative form:
             * the writer renders value.memory.symbol_id only under
             * SC_OPERAND_MEM_RIP, so a symbol in any other memory
             * operand would be silently dropped at render time. A
             * record form the M5 emitter never produces (W5-R3
             * MOD-1). */
            if (op->value.memory.symbol_id != 0u &&
                (op->flags & SC_OPERAND_MEM_RIP) == 0u) {
                return SC_INVALID_ARGUMENT;
            }
            /* Displacement fits int64 by type; nothing to check. */
            break;
        case SC_OPERAND_LABEL:
            if (op->value.label_id == 0u ||
                op->value.label_id >= spool->label_next) {
                return SC_INVALID_ARGUMENT;
            }
            if (op->flags != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            break;
        case SC_OPERAND_SYMBOL:
            if (op->value.symbol_id == 0u ||
                op->value.symbol_id == UINT32_MAX) {
                return SC_INVALID_ARGUMENT;
            }
            if (op->flags != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            break;
        default:
            /* Includes SC_OPERAND_NONE in an active slot and any
             * out of range kind value. */
            return SC_INVALID_ARGUMENT;
        }
    }
    return SC_OK;
}

/*
 * Full record validation for the append path (structural rules
 * included). Does not mutate spool state: definition and use
 * accounting happens only after the record is safely buffered.
 */
static SC_Status sc_spool_validate_append(const SC_Spool *spool,
                                          const SC_Instruction *record)
{
    SC_Status status;

    if (record->opcode == 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if (record->operand_count > 3u) {
        return SC_INVALID_ARGUMENT;
    }
    if (record->opcode <= SC_OP_STRUCTURAL_LAST) {
        /* Structural records carry no operands and no label mirror
         * except the label they define. */
        if (record->operand_count != 0u) {
            return SC_INVALID_ARGUMENT;
        }
        switch (record->opcode) {
        case SC_OP_TOMBSTONE:
        case SC_OP_FRAME_SIZE_PATCH:
            if (record->flags != 0u || record->reserved != 0u ||
                record->label_id != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            return SC_OK;
        case SC_OP_LABEL:
            if (record->flags != 0u || record->reserved != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            if (record->label_id == 0u ||
                record->label_id >= spool->label_next) {
                return SC_INVALID_ARGUMENT;
            }
            if (spool->label_defined[record->label_id] != 0u) {
                return SC_CORRUPT_DATA;
            }
            return SC_OK;
        case SC_OP_FUNCTION_BEGIN:
            /* Only as the first record; aux and reserved are
             * spool owned (the identity stamp) and not validated. */
            if (record->flags != 0u || record->label_id != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            if (spool->record_count != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            return SC_OK;
        case SC_OP_FUNCTION_END:
            if (record->flags != 0u || record->reserved != 0u ||
                record->label_id != 0u) {
                return SC_INVALID_ARGUMENT;
            }
            if (!spool->begin_seen) {
                return SC_INVALID_ARGUMENT;
            }
            return SC_OK;
        default:
            /* Undefined structural ids 6..255. */
            return SC_INVALID_ARGUMENT;
        }
    }
    if (record->opcode < SC_OP_TARGET_FIRST) {
        return SC_INVALID_ARGUMENT;
    }
    /* Target opcode record: format version 1 keeps flags and
     * reserved zero (instruction.h); aux is per opcode metadata
     * and opaque to the spool. */
    if (record->flags != 0u || record->reserved != 0u) {
        return SC_INVALID_ARGUMENT;
    }
    if (record->label_id != 0u && record->label_id >= spool->label_next) {
        /* A branch record's label mirror (instruction.h: label_id
         * is nonzero on branch records) must name an allocated
         * label. */
        return SC_INVALID_ARGUMENT;
    }
    status = sc_spool_validate_operands(spool, record);
    if (status != SC_OK) {
        return status;
    }
    return SC_OK;
}

/*
 * Buffers one validated record (with the FUNCTION_BEGIN identity
 * stamp applied). Flushing first when the buffer is full may fail;
 * on success the record is copied into the buffer and the counters
 * advance. Label use accounting is monotonic (see file header).
 */
static SC_Status sc_spool_buffer_record(SC_Spool *spool,
                                        const SC_Instruction *record)
{
    SC_Instruction copy = *record;

    if (copy.opcode == SC_OP_FUNCTION_BEGIN) {
        copy.aux = (uint32_t)(spool->header.function_identity &
                              0xFFFFFFFFu);
        copy.reserved = (uint32_t)(spool->header.function_identity >> 32);
    }
    if (spool->io_used + sizeof copy > SC_SPOOL_IO_BUFFER_BYTES) {
        SC_Status status = sc_spool_flush(spool);

        if (status != SC_OK) {
            return status;
        }
    }
    (void)sc_memcpy(spool->io_buffer + spool->io_used, &copy, sizeof copy);
    spool->io_used += sizeof copy;
    ++spool->record_count;
    ++spool->stat_appended;

    if (copy.opcode == SC_OP_LABEL) {
        spool->label_defined[copy.label_id] = 1u;
    } else if (copy.opcode >= SC_OP_TARGET_FIRST) {
        uint8_t i;

        if (copy.label_id != 0u) {
            ++spool->label_uses[copy.label_id];
        }
        for (i = 0u; i < copy.operand_count; ++i) {
            if (copy.operands[i].kind == SC_OPERAND_LABEL) {
                ++spool->label_uses[copy.operands[i].value.label_id];
            }
        }
    }
    if (copy.opcode == SC_OP_FUNCTION_BEGIN) {
        spool->begin_seen = true;
    } else if (copy.opcode == SC_OP_FUNCTION_END) {
        spool->end_seen = true;
    }
    return SC_OK;
}

/* ---- public interface ------------------------------------------------- */

SC_Status sc_spool_create(SC_Spool **out_spool, SC_String temp_dir,
                          SC_String function_name,
                          uint64_t function_identity,
                          uint32_t target_fingerprint,
                          SC_Arena *scratch)
{
    SC_Spool *spool;
    SC_File temp;
    char *path_buffer;
    size_t path_length = 0u;
    SC_Status status;

    if (out_spool == NULL || scratch == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    *out_spool = NULL;
    if (function_name.length == 0u || function_name.data == NULL) {
        return SC_INVALID_ARGUMENT;
    }

    /* Spool object and all workspace: borrowed scratch arena. */
    spool = sc_arena_alloc_zero(scratch, sizeof *spool,
                                _Alignof(SC_Spool));
    if (spool == NULL) {
        return SC_OUT_OF_MEMORY;
    }

    status = sc_file_open_temp(&temp, temp_dir,
                               sc_spool_cstr(SC_SPOOL_TEMP_PREFIX));
    if (status != SC_OK) {
        /* A missing or unusable directory surfaces as SC_IO_ERROR
         * from the file layer; argument shaped failures keep their
         * status. */
        return status;
    }

    path_buffer = sc_arena_alloc(scratch, SC_SPOOL_PATH_MAX, 1u);
    if (path_buffer == NULL) {
        /*
         * Arena exhausted before the name was copied into it, but
         * the descriptor is still open, so the authoritative
         * /proc/self/fd recovery still works into this failure
         * path stack window: unlink the just created file before
         * closing (design 4.9; W5-R3 MINOR-3 closed the former
         * leak). Close only when even this recovery fails; the
         * file header explains why no candidate sweep may
         * substitute for the name here.
         */
        char rescue[SC_SPOOL_PATH_MAX];
        size_t rescue_length = 0u;

        if (sc_spool_recover_path(&temp, rescue, sizeof rescue,
                                  &rescue_length)) {
            (void)sc_file_unlink(
                (SC_String){rescue, rescue_length});
        }
        sc_file_close(&temp);
        return SC_OUT_OF_MEMORY;
    }
    if (!sc_spool_recover_path(&temp, path_buffer, SC_SPOOL_PATH_MAX,
                               &path_length)) {
        /*
         * The name cannot be recovered: sc_file_open_temp does
         * not return it, and readlink(2), the only authoritative
         * channel, failed. Unlink is impossible without a name,
         * and the compiler's candidate sweep (src/compiler.c) is
         * forbidden here: any number of spools may be live at
         * once, and sweeping this process's candidates could
         * unlink another live spool's file. Close only; the
         * recognizable prefix makes the closed file a crash style
         * leftover, the documented design 4.9 residue (W5-R3
         * MINOR-3 documents the gap instead of faking an unlink).
         */
        sc_file_close(&temp);
        return SC_IO_ERROR;
    }

    spool->file = temp;
    spool->temp_path.data = path_buffer;
    spool->temp_path.length = path_length;
    spool->path_valid = true;
    spool->scratch = scratch;
    spool->target = NULL;
    spool->header.format_version = SC_SPOOL_FORMAT_VERSION;
    spool->header.record_size = (uint32_t)sizeof(SC_Instruction);
    spool->header.target_fingerprint = target_fingerprint;
    spool->header.reserved = 0u;
    spool->header.function_identity = function_identity;
    spool->header.record_count = 0u;
    spool->record_count = 0u;
    spool->label_next = 1u; /* label id 0 is never handed out */

    status = sc_file_write(&spool->file, &spool->header,
                           sizeof spool->header, NULL);
    if (status != SC_OK) {
        (void)sc_file_unlink(spool->temp_path);
        sc_file_close(&spool->file);
        return SC_IO_ERROR;
    }
    spool->stat_bytes = (uint64_t)sizeof(SC_SpoolHeader);

    spool->io_buffer = sc_arena_alloc(scratch, SC_SPOOL_IO_BUFFER_BYTES,
                                      _Alignof(SC_Instruction));
    if (spool->io_buffer == NULL) {
        (void)sc_file_unlink(spool->temp_path);
        sc_file_close(&spool->file);
        return SC_OUT_OF_MEMORY;
    }

    *out_spool = spool;
    return SC_OK;
}

SC_Status sc_spool_append(SC_Spool *spool, const SC_Instruction *record)
{
    SC_Status status;

    if (spool == NULL || record == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->poisoned) {
        return SC_IO_ERROR;
    }
    if (spool->finalized) {
        /* The label definition path keeps the brief's pinned
         * status; every other append after finalize is a caller
         * sequence error. */
        if (record->opcode == SC_OP_LABEL) {
            return SC_CORRUPT_DATA;
        }
        return SC_INVALID_ARGUMENT;
    }
    if (spool->end_seen) {
        /* FUNCTION_END is the last record of the function. */
        return SC_INVALID_ARGUMENT;
    }
    status = sc_spool_validate_append(spool, record);
    if (status != SC_OK) {
        return status;
    }
    return sc_spool_buffer_record(spool, record);
}

SC_Status sc_spool_read(SC_Spool *spool, uint64_t index,
                        SC_Instruction *out_record)
{
    SC_Status status;
    uint64_t offset;
    size_t got = 0u;

    if (spool == NULL || out_record == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->poisoned) {
        return SC_IO_ERROR;
    }
    /* Buffered appends must reach the file before any pread. */
    status = sc_spool_flush(spool);
    if (status != SC_OK) {
        return status;
    }
    status = sc_spool_validate_disk_header(spool);
    if (status != SC_OK) {
        return status;
    }
    if (index >= spool->record_count) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_spool_record_offset(index, &offset)) {
        return SC_INVALID_ARGUMENT;
    }
    status = sc_file_pread(&spool->file, out_record, sizeof *out_record,
                           offset, &got);
    if (status != SC_OK) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    if (got != sizeof *out_record) {
        return SC_CORRUPT_DATA;
    }
    return SC_OK;
}

SC_Status sc_spool_rewrite(SC_Spool *spool, uint64_t index,
                           const SC_Instruction *record)
{
    SC_Status status;
    SC_Instruction current;
    uint64_t offset;
    size_t got = 0u;

    if (spool == NULL || record == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->poisoned) {
        return SC_IO_ERROR;
    }
    if (spool->finalized) {
        /* M5 appends and reads; rewrites belong to the optimizer
         * passes that run before the spool is finalized. */
        return SC_INVALID_ARGUMENT;
    }
    status = sc_spool_flush(spool);
    if (status != SC_OK) {
        return status;
    }
    if (index >= spool->record_count) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_spool_record_offset(index, &offset)) {
        return SC_INVALID_ARGUMENT;
    }

    /* The current record's kind constrains the rewrite: label
     * definition slots and the delimiters stay stable (see the
     * file header). */
    status = sc_spool_validate_disk_header(spool);
    if (status != SC_OK) {
        return status;
    }
    status = sc_file_pread(&spool->file, &current, sizeof current, offset,
                           &got);
    if (status != SC_OK) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    if (got != sizeof current) {
        return SC_CORRUPT_DATA;
    }
    if (current.opcode == SC_OP_LABEL ||
        current.opcode == SC_OP_FUNCTION_BEGIN ||
        current.opcode == SC_OP_FUNCTION_END) {
        return SC_INVALID_ARGUMENT;
    }

    /* The new record may not become a definition or a delimiter,
     * and must pass the full append validation (an optimizer may
     * not smuggle an invalid record through the rewrite path). */
    if (record->opcode == SC_OP_LABEL ||
        record->opcode == SC_OP_FUNCTION_BEGIN ||
        record->opcode == SC_OP_FUNCTION_END) {
        return SC_INVALID_ARGUMENT;
    }
    status = sc_spool_validate_append(spool, record);
    if (status != SC_OK) {
        return status;
    }

    status = sc_file_pwrite(&spool->file, record, sizeof *record, offset,
                            &got);
    if (status != SC_OK) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    if (got != sizeof *record) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    spool->stat_bytes += (uint64_t)sizeof(SC_Instruction);

    /* Monotonic label use accounting for the new record's
     * references (see the file header). */
    if (record->opcode >= SC_OP_TARGET_FIRST) {
        uint8_t i;

        if (record->label_id != 0u) {
            ++spool->label_uses[record->label_id];
        }
        for (i = 0u; i < record->operand_count; ++i) {
            if (record->operands[i].kind == SC_OPERAND_LABEL) {
                ++spool->label_uses[record->operands[i].value.label_id];
            }
        }
    }
    return SC_OK;
}

uint64_t sc_spool_count(const SC_Spool *spool)
{
    if (spool == NULL) {
        return 0u;
    }
    return spool->record_count;
}

uint32_t sc_spool_new_label(SC_Spool *spool)
{
    uint32_t id;
    SC_Status status;

    if (spool == NULL) {
        return 0u;
    }
    if (spool->label_next == UINT32_MAX) {
        /* Ids are uint32 and 0 is never a label id: 0 reports
         * exhaustion to the caller (the header offers no status
         * out on this call). */
        return 0u;
    }
    id = spool->label_next;
    status = sc_spool_grow_labels(spool, (size_t)id);
    if (status != SC_OK) {
        return 0u;
    }
    ++spool->label_next;
    return id;
}

SC_Status sc_spool_label_here(SC_Spool *spool, uint32_t label_id)
{
    SC_Instruction record;

    if (spool == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (label_id == 0u || label_id >= spool->label_next) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->finalized) {
        return SC_CORRUPT_DATA;
    }

    /* The shared definition path: appending an SC_OP_LABEL record
     * (sc_spool_append revalidates and appends, and its LABEL
     * branch enforces the duplicate definition and post finalize
     * rules with the brief's statuses). */
    record = (SC_Instruction){0};
    record.opcode = SC_OP_LABEL;
    record.label_id = label_id;
    return sc_spool_append(spool, &record);
}

SC_Status sc_spool_finalize(SC_Spool *spool)
{
    uint32_t id;
    SC_Status status;

    if (spool == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->poisoned) {
        return SC_IO_ERROR;
    }
    if (spool->finalized) {
        /* Idempotent: a second finalize finds nothing left to do. */
        return SC_OK;
    }

    /* Every referenced label must be defined exactly once.
     * Duplicate definitions were rejected at definition time, so
     * the remaining check is used implies defined (design 3.7:
     * M5 emits no forward gotos, every branch target is defined
     * by finalize time). */
    for (id = 1u; id < spool->label_next; ++id) {
        if (spool->label_uses[id] != 0u &&
            spool->label_defined[id] == 0u) {
            return SC_CORRUPT_DATA;
        }
    }

    status = sc_spool_flush(spool);
    if (status != SC_OK) {
        return status;
    }
    spool->header.record_count = spool->record_count;
    status = sc_file_pwrite(&spool->file, &spool->header,
                            sizeof spool->header, 0u, NULL);
    if (status != SC_OK) {
        sc_spool_poison(spool);
        return SC_IO_ERROR;
    }
    spool->stat_bytes += (uint64_t)sizeof(SC_SpoolHeader);
    spool->finalized = true;
    return SC_OK;
}

SC_Status sc_spool_spill_slot_alloc(SC_Spool *spool, uint8_t width,
                                    uint32_t *out_slot)
{
    uint32_t cls;
    uint64_t size;
    uint64_t align;
    uint64_t mask;
    uint64_t start;
    SC_Status status;

    if (spool == NULL || out_slot == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_spool_spill_class(width, &cls)) {
        return SC_INVALID_ARGUMENT;
    }

    if (spool->free_count[cls] != 0u) {
        /* LIFO pop from the class free list (the reuse authority). */
        uint32_t id = spool->free_ids[cls][spool->free_count[cls] - 1u];

        --spool->free_count[cls];
        spool->slots[id].live = 1u;
        ++spool->spill_live;
        ++spool->spill_allocated;
        ++spool->spill_reused;
        if (spool->spill_live > spool->spill_peak) {
            spool->spill_peak = spool->spill_live;
        }
        *out_slot = id;
        return SC_OK;
    }

    if (spool->slot_count == UINT32_MAX) {
        /* Slot ids are uint32 indices; there is no slot count
         * ceiling below that (design 5.5.5). */
        return SC_LIMIT_EXCEEDED;
    }
    status = sc_spool_grow_slots(spool, spool->slot_count + 1u);
    if (status != SC_OK) {
        return status;
    }

    size = sc_spool_slot_size(spool, width);
    align = sc_spool_slot_align(spool, width);
    mask = align - 1u;
    if (ckd_add(&start, spool->spill_cursor, mask)) {
        return SC_OVERFLOW;
    }
    start &= ~mask;
    /* slot_count is at most UINT32_MAX and every slot is at most
     * 255 bytes, so the cursor stays far below INT64_MAX and the
     * deep edge addition cannot overflow; the check remains for
     * format honesty. */
    if (ckd_add(&start, start, size)) {
        return SC_OVERFLOW;
    }

    spool->slots[spool->slot_count].offset = start;
    spool->slots[spool->slot_count].width = (uint32_t)width;
    spool->slots[spool->slot_count].live = 1u;
    ++spool->slot_count;
    spool->spill_cursor = start;
    ++spool->spill_live;
    ++spool->spill_allocated;
    if (spool->spill_live > spool->spill_peak) {
        spool->spill_peak = spool->spill_live;
    }
    *out_slot = (uint32_t)(spool->slot_count - 1u);
    return SC_OK;
}

void sc_spool_spill_slot_release(SC_Spool *spool, uint32_t slot)
{
    uint32_t cls;

    if (spool == NULL) {
        return;
    }
    if ((size_t)slot >= spool->slot_count) {
        return; /* unknown id: a no operation */
    }
    if (spool->slots[slot].live == 0u) {
        return; /* double release: a no operation, list stays clean */
    }
    if (!sc_spool_spill_class((uint8_t)spool->slots[slot].width, &cls)) {
        return; /* unreachable: stored widths are class valid */
    }
    spool->slots[slot].live = 0u;
    --spool->spill_live;
    /* A free list growth failure is fail safe: the slot stays
     * non live but is not reused (memory cost, no corruption). */
    (void)sc_spool_freelist_push(spool, cls, slot);
}

SC_Status sc_spool_spill_slot_operand(const SC_Spool *spool,
                                      uint32_t slot, uint8_t width,
                                      SC_Operand *out_operand)
{
    SC_Operand operand;
    SC_ResourceId frame_base;

    if (spool == NULL || out_operand == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if ((size_t)slot >= spool->slot_count) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->slots[slot].live == 0u) {
        /* A released slot has no frame location to name: its bytes
         * may already serve another live value (W5-R3 MINOR-7;
         * release is idempotent and reuse is the free list's
         * job, so "not live" is the rejection condition). */
        return SC_INVALID_ARGUMENT;
    }
    if (!sc_spool_width_valid(width)) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->slots[slot].width != (uint32_t)width) {
        /* M5 slots are width class pure: a slot serves the width
         * it was sized for (the M6 frame layout may repack). */
        return SC_INVALID_ARGUMENT;
    }
    if (spool->target == NULL) {
        /* The frame base resource is target data; without a bound
         * description no memory operand can be built. */
        return SC_INVALID_ARGUMENT;
    }
    frame_base = sc_target_frame_base(spool->target);
    if (frame_base == SC_RESOURCE_INVALID || frame_base > UINT8_MAX) {
        /* SC_Operand base is uint8; a description with more than
         * 255 resources cannot express its frame base here. */
        return SC_INVALID_ARGUMENT;
    }

    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = width;
    operand.base = (uint8_t)frame_base;
    operand.scale = 0u;
    operand.index = 0u;
    operand.segment = 0u;
    operand.flags = 0u; /* RIP relative is clear: slots are frame
                         * base relative */
    operand.value.memory.displacement =
        -(int64_t)spool->slots[slot].offset;
    operand.value.memory.symbol_id = 0u;
    operand.value.memory.relocation_kind = 0u;
    *out_operand = operand;
    return SC_OK;
}

uint32_t sc_spool_spill_slot_peak(const SC_Spool *spool)
{
    if (spool == NULL) {
        return 0u;
    }
    return spool->spill_peak;
}

uint32_t sc_spool_spill_slots_allocated(const SC_Spool *spool)
{
    if (spool == NULL) {
        return 0u;
    }
    return spool->spill_allocated;
}

uint32_t sc_spool_spill_slots_reused(const SC_Spool *spool)
{
    if (spool == NULL) {
        return 0u;
    }
    return spool->spill_reused;
}

void sc_spool_destroy(SC_Spool *spool)
{
    if (spool == NULL) {
        return;
    }
    /* Unlink while the descriptor is still open, then close: every
     * destroy path removes the file (design 4.9). An unlink
     * failure is not recoverable here (the name may already be
     * gone); the close always runs. The scratch arena is the
     * caller's and is not touched. */
    if (spool->path_valid) {
        (void)sc_file_unlink(spool->temp_path);
    }
    sc_file_close(&spool->file);
}

uint64_t sc_spool_stat_appended(const SC_Spool *spool)
{
    if (spool == NULL) {
        return 0u;
    }
    return spool->stat_appended;
}

uint64_t sc_spool_stat_bytes_written(const SC_Spool *spool)
{
    if (spool == NULL) {
        return 0u;
    }
    return spool->stat_bytes;
}

bool sc_spool_finalized(const SC_Spool *spool)
{
    if (spool == NULL) {
        return false;
    }
    return spool->finalized;
}

SC_Status sc_spool_set_target(SC_Spool *spool,
                              const struct SC_TargetDesc *target)
{
    if (spool == NULL || target == NULL) {
        return SC_INVALID_ARGUMENT;
    }
    if (spool->record_count != 0u) {
        /* The contract binds the description before the first
         * append; binding later would retrovalidate nothing. */
        return SC_INVALID_ARGUMENT;
    }
    spool->target = target;
    return SC_OK;
}
