/*
 * Instruction spool tests (design sections 3.1, 3.7, 4.9, 5.1, 5.5.5;
 * the test battery of the W5-B brief).
 *
 * These tests link with the target description module (src/target.c
 * plus the generated src/target_x86_64.c): the spill slot geometry
 * and the frame base resource are target facts reached through the
 * description accessors, and the record validation cases need a
 * bound description ("unknown resource when a target is bound").
 * Resource ids used below come from the identity contract pinned in
 * src/target_x86_64.h; tests may name target constants, the spool
 * module may not.
 *
 * The test binary runs from the repository root (the make harness
 * does): the spool is created with the temp directory "build",
 * created by the fixture when missing. The scstd file layer has no
 * mkdir service, so the fixture calls POSIX mkdir(2) directly; this
 * is test infrastructure, not compiler code, and matches the
 * pattern of tests/regalloc/regalloc_test.c.
 *
 * sc_spool_create does not return the generated temporary name and
 * src/instruction.h exposes no path accessor, so the destroy test
 * cannot open the file by name. It counts directory entries with the
 * recognizable "scspool." prefix (design 4.9) before create, with
 * the spool live, and after destroy: the unlink guarantee is the
 * count returning to its baseline, with the live spool observed as
 * exactly one entry above it. The header identity tamper test needs
 * the name itself: it scans the same directory for "scspool."
 * candidates and matches the on disk SC_SpoolHeader's
 * function_identity (unique per test), which is the only channel
 * that distinguishes the live spool's file from crash leftovers.
 *
 * Label ids, function identities, and opcode ids in the fixtures
 * are test data, not architecture facts. No GCC probes were needed:
 * no C23 semantic corner arises in this battery.
 */

#define _POSIX_C_SOURCE 200809L /* mkdir(2), dirent */

#include "instruction.h"
#include "target.h"
#include "target_x86_64.h"
#include "scstd/arena.h"
#include "scstd/file.h"
#include "test_harness.h"

#include <dirent.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

/* ---- fixture helpers --------------------------------------------------- */

/*
 * Ensures the temp directory exists. EEXIST is success: another
 * fixture or a parallel test binary may have created it first.
 */
static bool it_ensure_build_dir(void)
{
    return mkdir("build", 0775) == 0 || errno == EEXIST;
}

static SC_String it_str(const char *text)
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
 * Activates the built in description once per process and returns
 * it. Every test that needs a bound description calls this.
 */
static const SC_TargetDesc *it_target(void)
{
    if (sc_target_active() == NULL && sc_target_activate() != SC_OK) {
        return NULL;
    }
    return sc_target_active();
}

/*
 * Creates one spool in "build". bind selects whether the active
 * description is bound before the first append (the validation and
 * spill operand tests need it bound; the unbound acceptance cases
 * need it not). identity is test data stamped into the spool header
 * and the FUNCTION_BEGIN record. False on any setup failure.
 */
static bool it_create(SC_Arena *scratch, SC_Spool **spool, bool bind,
                      uint64_t identity)
{
    const SC_TargetDesc *target;
    SC_Status status;

    if (!it_ensure_build_dir()) {
        return false;
    }
    if (sc_arena_init(scratch, 0u, 0u) != SC_OK) {
        return false;
    }
    if (bind) {
        target = it_target();
        if (target == NULL) {
            sc_arena_destroy(scratch);
            return false;
        }
        status = sc_spool_create(spool, it_str("build"),
                                 it_str("it_test"), identity,
                                 sc_target_fingerprint(target), scratch);
        if (status != SC_OK) {
            sc_arena_destroy(scratch);
            return false;
        }
        if (sc_spool_set_target(*spool, target) != SC_OK) {
            sc_spool_destroy(*spool);
            sc_arena_destroy(scratch);
            return false;
        }
        return true;
    }
    status = sc_spool_create(spool, it_str("build"), it_str("it_test"),
                             identity, 0x5EEDu, scratch);
    if (status != SC_OK) {
        sc_arena_destroy(scratch);
        return false;
    }
    return true;
}

static void it_destroy(SC_Spool *spool, SC_Arena *scratch)
{
    sc_spool_destroy(spool);
    sc_arena_destroy(scratch);
}

/* ---- record builders --------------------------------------------------- */

static SC_Instruction it_rec(uint16_t opcode)
{
    SC_Instruction record = {0};

    record.opcode = opcode;
    return record;
}

static SC_Operand it_reg_operand(uint8_t id, uint8_t width)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_REGISTER;
    operand.width = width;
    operand.reg = id;
    return operand;
}

static SC_Operand it_imm_operand(uint64_t value, uint8_t width)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_IMMEDIATE;
    operand.width = width;
    operand.value.immediate = value;
    return operand;
}

static SC_Operand it_label_operand(uint32_t label_id)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_LABEL;
    operand.value.label_id = label_id;
    return operand;
}

static SC_Operand it_symbol_operand(uint32_t symbol_id)
{
    SC_Operand operand = {0};

    operand.kind = SC_OPERAND_SYMBOL;
    operand.value.symbol_id = symbol_id;
    return operand;
}

/* One two register instruction: opcode with REGISTER operands. */
static SC_Instruction it_rr(uint16_t opcode, uint8_t dst, uint8_t src,
                            uint8_t width)
{
    SC_Instruction record = it_rec(opcode);

    record.operand_count = 2u;
    record.operands[0] = it_reg_operand(dst, width);
    record.operands[1] = it_reg_operand(src, width);
    return record;
}

/* One branch record: the label rides the operand slot and the
 * record's label_id mirror (the spool validates both). */
static SC_Instruction it_branch(uint16_t opcode, uint8_t condition,
                                uint32_t label_id)
{
    SC_Instruction record = it_rec(opcode);

    record.operand_count = 1u;
    record.aux = condition;
    record.label_id = label_id;
    record.operands[0] = it_label_operand(label_id);
    return record;
}

/*
 * Counts "scspool." prefixed entries in "build" (the recognizable
 * prefix of design 4.9). opendir failure reads as zero: every test
 * that uses the count has created the directory beforehand.
 */
static size_t it_spool_file_count(void)
{
    static const char prefix[] = "scspool.";
    DIR *dir = opendir("build");
    struct dirent *entry;
    size_t count = 0u;
    size_t i;

    if (dir == NULL) {
        return 0u;
    }
    while ((entry = readdir(dir)) != NULL) {
        bool matches = true;

        for (i = 0u; i + 1u < sizeof(prefix); ++i) {
            if (entry->d_name[i] != prefix[i]) {
                matches = false;
                break;
            }
        }
        if (matches) {
            ++count;
        }
    }
    closedir(dir);
    return count;
}

/* ---- tests ------------------------------------------------------------- */

/*
 * 1. Create, append, read round trip: a full function stream
 *    (BEGIN, two instructions, END) reads back record by record
 *    with every field preserved, the count matches, out of range
 *    reads are rejected, and finalize succeeds twice (idempotent).
 */
static void create_append_read_roundtrip(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Instruction back;
    SC_Status status;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_EAX, (uint8_t)SC_RES_ECX,
                   4u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rec(SC_OP_FUNCTION_END);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 4u);

    /* The reads run before finalize: buffered appends must reach
     * the file transparently. */
    status = sc_spool_read(spool, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_FUNCTION_BEGIN);

    status = sc_spool_read(spool, 1u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(back.operand_count, 2u);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].kind, SC_OPERAND_REGISTER);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].reg, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].width, 8u);
    SC_TEST_ASSERT_EQ_U64(back.operands[1].reg, (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(back.operands[2].kind, SC_OPERAND_NONE);

    status = sc_spool_read(spool, 3u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_FUNCTION_END);

    status = sc_spool_read(spool, 4u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Post finalize reads still succeed; the header now also
     * carries the record count on disk. */
    status = sc_spool_read(spool, 2u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].reg, (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].width, 4u);

    it_destroy(spool, &arena);
}

/*
 * 2. The FUNCTION_BEGIN identity stamp: aux carries the low 32 bits
 *    of the function identity and reserved the high 32 bits (the
 *    documented M5 transport; caller supplied aux and reserved are
 *    ignored, not validated).
 */
static void begin_identity_stamp(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Instruction back;
    SC_Status status;

    SC_TEST_ASSERT(it_create(&arena, &spool, true,
                             0x0000000200000001u));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    record.aux = 0xDEADF00Du;      /* spool owned: overwritten */
    record.reserved = 0xBAD1DEA5u; /* spool owned: overwritten */
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_read(spool, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.aux, 0x00000001u);
    SC_TEST_ASSERT_EQ_U64(back.reserved, 0x00000002u);

    it_destroy(spool, &arena);
}

/*
 * 3. Rewrite: a target record slot is overwritten in place and the
 *    read reflects the rewrite. Definition and delimiter slots
 *    (LABEL, BEGIN, END) are not rewritable, a rewrite may not turn
 *    a record into one of those kinds, out of range indexes are
 *    rejected, and no rewrite is accepted after finalize.
 */
static void rewrite_readback_and_rules(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Instruction back;
    SC_Status status;
    uint32_t label_id;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 3u));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rr(SC_OP_ADD, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RDX,
                   8u);
    status = sc_spool_rewrite(spool, 1u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_read(spool, 1u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(back.operands[1].reg, (uint64_t)SC_RES_RDX);

    /* TOMBSTONE is the M6 optimizer's rewrite target: allowed. */
    record = it_rec(SC_OP_TOMBSTONE);
    status = sc_spool_rewrite(spool, 1u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_read(spool, 1u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_TOMBSTONE);

    /* The delimiter slot is stable. */
    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    status = sc_spool_rewrite(spool, 0u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* No rewrite may become a definition or a delimiter. */
    record = it_rec(SC_OP_FUNCTION_END);
    status = sc_spool_rewrite(spool, 1u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    record = it_rec(SC_OP_LABEL);
    status = sc_spool_rewrite(spool, 1u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Index bounds. */
    record = it_rec(SC_OP_TOMBSTONE);
    status = sc_spool_rewrite(spool, 2u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_rewrite(NULL, 0u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Rewriting a LABEL definition slot is rejected once one
     * exists. */
    label_id = sc_spool_new_label(spool);
    SC_TEST_ASSERT_EQ_U64(label_id, 1u);
    status = sc_spool_label_here(spool, label_id);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_rewrite(spool, 2u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_rewrite(spool, 1u, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    it_destroy(spool, &arena);
}

/*
 * 4. Opcode space validation: opcode zero, undefined structural
 *    ids (6..255), and target records with spool owned fields set
 *    (flags, reserved) are rejected.
 */
static void append_rejects_bad_opcodes(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Status status;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    record = it_rec(0u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(6u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(255u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Target record with spool owned fields set. */
    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    record.flags = 1u;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    record.reserved = 7u;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_appended(spool), 0u);

    it_destroy(spool, &arena);
}

/*
 * 5. Operand shape validation on a bound spool: too many operands,
 *    bad widths, unknown resource ids (reg, memory base, memory
 *    index), bad scale, undefined flag bits, segment overrides,
 *    NONE in an active slot, unknown label references, and symbol
 *    id sentinels. Also the documented unbound reading: without a
 *    bound description any nonzero resource id is accepted (the
 *    driver binds before the first append; tests may not).
 */
static void append_rejects_operand_shapes(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Operand operand;
    SC_Status status;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    record = it_rec(SC_OP_MOV);
    record.operand_count = 4u; /* rejected before any slot is read */
    record.operands[0] = it_reg_operand((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = it_reg_operand((uint8_t)SC_RES_RCX, 8u);
    record.operands[2] = it_reg_operand((uint8_t)SC_RES_RDX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Register width outside the scalar profile. */
    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   3u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Resource id 0 is never valid, bound or not. */
    record = it_rr(SC_OP_MOV, 0u, (uint8_t)SC_RES_RCX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Unknown resource with a bound target: past the description
     * resource count. */
    record = it_rr(SC_OP_MOV, 200u, (uint8_t)SC_RES_RCX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Memory operand forms. */
    record = it_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = 8u;
    operand.base = 200u; /* unknown base resource */
    operand.value.memory.displacement = -8;
    record.operands[0] = operand;
    record.operands[1] = it_reg_operand((uint8_t)SC_RES_RAX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    operand.base = (uint8_t)SC_RES_RBP;
    operand.index = 200u; /* unknown index resource */
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    operand.index = (uint8_t)SC_RES_RAX;
    operand.scale = 3u; /* scale outside {0,1,2,4,8} */
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    operand.scale = 8u;
    operand.flags = (uint8_t)(SC_OPERAND_MEM_RIP << 1); /* undefined
                                                         * flag bit */
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    operand.flags = 0u;
    operand.segment = 1u; /* no segment overrides in M5 */
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    operand.segment = 0u;
    operand.width = 16u; /* memory width outside the profile */
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Immediate with a bad width. */
    operand = it_imm_operand(42u, 16u);
    record = it_rec(SC_OP_MOV);
    record.operand_count = 2u;
    record.operands[0] = it_reg_operand((uint8_t)SC_RES_RAX, 8u);
    record.operands[1] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* NONE in an active slot and an out of range kind. */
    record = it_rec(SC_OP_MOV);
    record.operand_count = 1u;
    record.operands[0] = (SC_Operand){0};
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    operand = (SC_Operand){0};
    operand.kind = 200u;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Label references: zero is never a label id and ids must be
     * allocated by this spool. */
    record = it_rec(SC_OP_JMP);
    record.operand_count = 1u;
    record.operands[0] = it_label_operand(0u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record.operands[0] = it_label_operand(1u); /* not allocated */
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Branch records also carry the label in the label_id mirror;
     * an unallocated mirror id is rejected even when the record
     * has no operand slot at all. */
    record = it_rec(SC_OP_JMP);
    record.operand_count = 0u;
    record.label_id = 1u; /* no label allocated yet */
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Symbol id sentinels. */
    record = it_rec(SC_OP_MOV);
    record.operand_count = 1u;
    record.operands[0] = it_symbol_operand(0u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record.operands[0] = it_symbol_operand(UINT32_MAX);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Nothing above may have been buffered. */
    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 0u);

    /* Valid shapes still append: RIP relative memory with a symbol
     * relocation, scale 8 base plus index, and a plain symbol
     * operand. */
    record = it_rec(SC_OP_MOV);
    record.operand_count = 2u;
    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = 8u;
    operand.flags = SC_OPERAND_MEM_RIP;
    operand.value.memory.displacement = 16;
    operand.value.memory.symbol_id = 5u;
    record.operands[0] = operand;
    record.operands[1] = it_reg_operand((uint8_t)SC_RES_RAX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* An allocated mirror id with no operand slot is accepted:
     * operand shape is the spool's contract, per opcode operand
     * semantics are the selector's (documented in
     * src/instruction.c). */
    {
        uint32_t branch_label = sc_spool_new_label(spool);

        SC_TEST_ASSERT_EQ_U64(branch_label, 1u);
        record = it_rec(SC_OP_JMP);
        record.label_id = branch_label;
        status = sc_spool_append(spool, &record);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 2u);
    }

    it_destroy(spool, &arena);

    /* The unbound reading: no description bound, any nonzero
     * resource id is accepted (documented in src/instruction.c;
     * the driver binds the target before the first append). */
    SC_TEST_ASSERT(it_create(&arena, &spool, false, 1u));
    record = it_rr(SC_OP_MOV, 200u, (uint8_t)SC_RES_RCX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    it_destroy(spool, &arena);
}

/*
 * 6. Structural order rules: FUNCTION_BEGIN only as the first
 *    record, at most once; FUNCTION_END only after BEGIN and as
 *    the last record; structural records carry no operands and no
 *    spool owned fields except their own payload.
 */
static void structural_order_rules(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Status status;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    /* END before BEGIN. */
    record = it_rec(SC_OP_FUNCTION_END);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* BEGIN must be the first record: any earlier record, even a
     * structural one, blocks it. */
    record = it_rec(SC_OP_TOMBSTONE);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    it_destroy(spool, &arena);

    /* A fresh spool for the positive ordering sequence. */
    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    record.operand_count = 1u; /* structural records carry none */
    record.operands[0] = it_reg_operand((uint8_t)SC_RES_RAX, 8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    record.flags = 1u;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    record.label_id = 1u;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Second BEGIN: rejected. */
    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Structural payloads: TOMBSTONE and the frame size patch take
     * no operands and no label mirror. */
    record = it_rec(SC_OP_TOMBSTONE);
    record.label_id = 1u;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(SC_OP_TOMBSTONE);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rec(SC_OP_FRAME_SIZE_PATCH);
    record.aux = 48u; /* the M6 frame size placeholder payload */
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* END with spool owned fields set. */
    record = it_rec(SC_OP_FUNCTION_END);
    record.reserved = 1u;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(SC_OP_FUNCTION_END);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Nothing may follow FUNCTION_END. */
    record = it_rec(SC_OP_TOMBSTONE);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 4u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_appended(spool), 4u);

    it_destroy(spool, &arena);
}

/*
 * 7. Label lifecycle, happy path: ids are sequential from 1 (0 is
 *    never handed out), definitions arrive through either path
 *    (sc_spool_label_here and an appended SC_OP_LABEL record share
 *    one definition table), branches reference labels through both
 *    the operand slot and the label_id mirror, and finalize
 *    accepts the stream.
 */
static void label_lifecycle_ok(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Status status;
    uint32_t label_one;
    uint32_t label_two;
    uint32_t label_three;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    SC_TEST_ASSERT_EQ_U64(sc_spool_new_label(NULL), 0u);

    label_one = sc_spool_new_label(spool);
    SC_TEST_ASSERT_EQ_U64(label_one, 1u);
    label_two = sc_spool_new_label(spool);
    SC_TEST_ASSERT_EQ_U64(label_two, 2u);
    label_three = sc_spool_new_label(spool);
    SC_TEST_ASSERT_EQ_U64(label_three, 3u);

    /* Unknown ids are rejected. */
    status = sc_spool_label_here(NULL, label_one);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_label_here(spool, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_label_here(spool, 99u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Definition through the dedicated call. */
    status = sc_spool_label_here(spool, label_one);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Definition through the appended record. */
    record = it_rec(SC_OP_LABEL);
    record.label_id = label_two;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Branches reference both defined labels and one another. */
    record = it_branch(SC_OP_JCC, (uint8_t)SC_COND_X86_64_E,
                       label_two);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_branch(SC_OP_JMP, 0u, label_one);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rec(SC_OP_FUNCTION_END);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    it_destroy(spool, &arena);
}

/*
 * 8. Label failure paths: a duplicate definition fails with
 *    SC_CORRUPT_DATA through both definition paths, a referenced
 *    but undefined label fails finalize with SC_CORRUPT_DATA (the
 *    spool stays usable, so the missing definition can still be
 *    appended and the retry succeeds), and after a successful
 *    finalize label definitions fail SC_CORRUPT_DATA while every
 *    other append fails SC_INVALID_ARGUMENT.
 */
static void label_failures(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Status status;
    uint32_t label_one;
    uint32_t label_two;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    label_one = sc_spool_new_label(spool);
    label_two = sc_spool_new_label(spool);
    SC_TEST_ASSERT_EQ_U64(label_two, 2u);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_label_here(spool, label_one);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* Duplicate through the same path. */
    status = sc_spool_label_here(spool, label_one);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_CORRUPT_DATA);

    /* Duplicate through the appended record path. */
    record = it_rec(SC_OP_LABEL);
    record.label_id = label_one;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_CORRUPT_DATA);

    /* A branch references label two, which is not defined yet. */
    record = it_branch(SC_OP_JCC, (uint8_t)SC_COND_X86_64_NE,
                       label_two);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_CORRUPT_DATA);

    /* The failed finalize left the spool open: the missing
     * definition can still arrive and the retry succeeds. */
    status = sc_spool_label_here(spool, label_two);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* After finalize: the label path keeps its pinned status, the
     * general append path reports the sequence error. */
    status = sc_spool_label_here(spool, label_one);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_CORRUPT_DATA);

    record = it_rec(SC_OP_LABEL);
    record.label_id = label_one;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_CORRUPT_DATA);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    it_destroy(spool, &arena);
}

/*
 * 9. Spill slot counters (the brief's exact scenario): alloc 3,
 *    release 2, alloc 2: the reuse counter reads 2 and the peak
 *    live count 3. Reused slots keep their byte offsets (LIFO pop
 *    from the width class free list), releases of unknown or
 *    already dead ids are no operations, a released and not yet
 *    reused slot has no operand (rejected, W5-R3 MINOR-7), and a
 *    different width class does not reuse another class's slots.
 */
static void spill_slot_counters(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Operand operand;
    SC_Status status;
    uint32_t slot[3];

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    /* Bad width classes are rejected outright. */
    status = sc_spool_spill_slot_alloc(spool, 3u, &slot[0]);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_alloc(spool, 0u, &slot[0]);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_alloc(NULL, 8u, &slot[0]);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_alloc(spool, 8u, NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    status = sc_spool_spill_slot_alloc(spool, 8u, &slot[0]);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_spill_slot_alloc(spool, 8u, &slot[1]);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_spill_slot_alloc(spool, 8u, &slot[2]);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(slot[0], 0u);
    SC_TEST_ASSERT_EQ_U64(slot[1], 1u);
    SC_TEST_ASSERT_EQ_U64(slot[2], 2u);

    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(spool), 3u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(spool), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(spool), 3u);

    /* Release two, then allocate two: both come from the free
     * list (LIFO: the most recently released id first). */
    sc_spool_spill_slot_release(spool, slot[1]);
    sc_spool_spill_slot_release(spool, slot[2]);

    {
        uint32_t again_one = 0u;
        uint32_t again_two = 0u;

        status = sc_spool_spill_slot_alloc(spool, 8u, &again_one);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(again_one, slot[2]);
        status = sc_spool_spill_slot_alloc(spool, 8u, &again_two);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(again_two, slot[1]);
    }

    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(spool), 5u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(spool), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(spool), 3u);

    /* Unknown and double releases are no operations: counters do
     * not move. */
    sc_spool_spill_slot_release(spool, 99u);
    sc_spool_spill_slot_release(NULL, 0u);
    sc_spool_spill_slot_release(spool, slot[0]);
    sc_spool_spill_slot_release(spool, slot[0]);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(spool), 5u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(spool), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(spool), 3u);

    /* A different width class does not borrow another class's
     * free entries: a fresh slot id is issued. */
    {
        uint32_t narrow = 0u;

        status = sc_spool_spill_slot_alloc(spool, 1u, &narrow);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(narrow, 3u);
        SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(spool),
                              6u);
        SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(spool), 2u);
    }

    /* The reused slots kept their original byte offsets: with the
     * x86-64 spill geometry (8 byte slots, 8 byte alignment) the
     * displacements are -16 and -24 for the two slots the free
     * list served again. slot[0] is released and not reused: its
     * operand is rejected while the slot is not live (W5-R3
     * MINOR-7). */
    status = sc_spool_spill_slot_operand(spool, slot[0], 8u,
                                         &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_operand(spool, slot[1], 8u,
                                         &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)operand.value.memory.displacement,
                          (uint64_t)(int64_t)-16);
    status = sc_spool_spill_slot_operand(spool, slot[2], 8u,
                                         &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)operand.value.memory.displacement,
                          (uint64_t)(int64_t)-24);

    /* Re-allocating the width class pops slot[0] from the free
     * list (LIFO): live again, its operand keeps the original -8
     * offset. */
    {
        uint32_t again_zero = 0u;

        status = sc_spool_spill_slot_alloc(spool, 8u, &again_zero);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(again_zero, slot[0]);
        status = sc_spool_spill_slot_operand(spool, again_zero, 8u,
                                             &operand);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)operand.value.memory.displacement,
            (uint64_t)(int64_t)-8);
    }

    it_destroy(spool, &arena);
}

/*
 * 10. Spill slot operand fields: the operand is a frame base
 *     relative memory operand of the requested width with a
 *     strictly negative displacement, RIP clear, no index, no
 *     scale, no segment, and no relocation. Width class purity:
 *     a slot serves only the width it was sized for. Without a
 *     bound description no operand can be built.
 */
static void spill_slot_operand_fields(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    const SC_TargetDesc *target;
    SC_Operand operand;
    SC_Status status;
    uint32_t slot;

    target = it_target();
    SC_TEST_ASSERT(target != NULL);

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    status = sc_spool_spill_slot_alloc(spool, 8u, &slot);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_spill_slot_operand(spool, slot, 8u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(operand.kind, SC_OPERAND_MEMORY);
    SC_TEST_ASSERT_EQ_U64(operand.width, 8u);
    SC_TEST_ASSERT_EQ_U64(operand.base,
                          (uint64_t)sc_target_frame_base(target));
    SC_TEST_ASSERT_EQ_U64(operand.index, 0u);
    SC_TEST_ASSERT_EQ_U64(operand.scale, 0u);
    SC_TEST_ASSERT_EQ_U64(operand.segment, 0u);
    SC_TEST_ASSERT_EQ_U64(operand.flags, 0u);
    SC_TEST_ASSERT((int64_t)operand.value.memory.displacement < 0);
    SC_TEST_ASSERT_EQ_U64(operand.value.memory.symbol_id, 0u);
    SC_TEST_ASSERT_EQ_U64(operand.value.memory.relocation_kind, 0u);

    /* Argument validation. */
    status = sc_spool_spill_slot_operand(NULL, slot, 8u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_operand(spool, 99u, 8u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_operand(spool, slot, 3u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    status = sc_spool_spill_slot_operand(spool, slot, 8u, NULL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Width class purity: an 8 byte slot does not serve a 4 byte
     * request. */
    status = sc_spool_spill_slot_operand(spool, slot, 4u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    it_destroy(spool, &arena);

    /* Without a bound description the frame base is unknown and
     * no operand can be built (slots themselves still allocate,
     * with the natural width fallback geometry). */
    SC_TEST_ASSERT(it_create(&arena, &spool, false, 1u));
    status = sc_spool_spill_slot_alloc(spool, 1u, &slot);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_spill_slot_operand(spool, slot, 1u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);
    it_destroy(spool, &arena);
}

/*
 * 11. Statistics counters: appended counts every accepted record,
 *     bytes written counts every byte pushed through the file
 *     layer (the 32 byte header at creation, 88 bytes per flushed
 *     record, and the 32 byte header rewrite at finalize), and
 *     reads add no traffic. Interleaved reads before finalize
 *     move flushes earlier without changing the total.
 */
static void stats_counters(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Instruction back;
    SC_Status status;
    uint64_t expected_records = 4u;
    uint64_t expected_bytes =
        (uint64_t)sizeof(SC_SpoolHeader) +
        expected_records * (uint64_t)sizeof(SC_Instruction) +
        (uint64_t)sizeof(SC_SpoolHeader);

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    /* A read between appends forces an early flush; the byte
     * total must not change. */
    status = sc_spool_read(spool, 1u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rr(SC_OP_ADD, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RDX,
                   8u);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rec(SC_OP_FUNCTION_END);
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    status = sc_spool_finalize(spool);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_appended(spool),
                          expected_records);
    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_bytes_written(spool),
                          expected_bytes);

    /* Reads and the NULL spool. */
    status = sc_spool_read(spool, 2u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_bytes_written(spool),
                          expected_bytes);
    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_appended(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_stat_bytes_written(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_count(NULL), 0u);

    it_destroy(spool, &arena);
}

/*
 * 12. Destroy unlinks the temporary file on every path (design
 *     4.9): the recognizable "scspool." entry exists while the
 *     spool is live and is gone after destroy. The count based
 *     check tolerates leftovers of other suites (see the file
 *     header). destroy of a NULL spool is a no operation.
 */
static void destroy_unlinks_temp_file(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    size_t baseline;
    size_t during;

    SC_TEST_ASSERT(it_ensure_build_dir());
    baseline = it_spool_file_count();

    SC_TEST_ASSERT(it_create(&arena, &spool, false, 1u));
    during = it_spool_file_count();
    SC_TEST_ASSERT_EQ_U64(during, (uint64_t)baseline + 1u);

    sc_spool_destroy(spool);
    SC_TEST_ASSERT_EQ_U64(it_spool_file_count(), (uint64_t)baseline);

    sc_arena_destroy(&arena);
    sc_spool_destroy(NULL);
}

/*
 * 13. Create failure paths: a nonexistent directory surfaces as
 *     SC_IO_ERROR (the file layer's mapping of a failed open),
 *     argument shaped failures keep SC_INVALID_ARGUMENT, and the
 *     out parameter is cleared on every failure.
 */
static void create_failure_paths(void)
{
    SC_Arena arena;
    SC_Spool *spool;

    SC_TEST_ASSERT(it_ensure_build_dir());
    SC_TEST_ASSERT(sc_arena_init(&arena, 0u, 0u) == SC_OK);

    spool = NULL;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_create(&spool,
                                  it_str("build/no_such_dir_xyz"),
                                  it_str("it_test"), 1u, 0u, &arena),
        (uint64_t)SC_IO_ERROR);
    SC_TEST_ASSERT(spool == NULL);

    spool = NULL;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_create(NULL, it_str("build"),
                                  it_str("it_test"), 1u, 0u, &arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(spool == NULL);

    /* An empty or NULL name is rejected before any file work. */
    spool = NULL;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_create(&spool, it_str("build"),
                                  (SC_String){0}, 1u, 0u, &arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(spool == NULL);

    {
        SC_String bad_name;

        bad_name.data = NULL;
        bad_name.length = 5u;
        spool = NULL;
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)sc_spool_create(&spool, it_str("build"),
                                      bad_name, 1u, 0u, &arena),
            (uint64_t)SC_INVALID_ARGUMENT);
        SC_TEST_ASSERT(spool == NULL);
    }

    spool = NULL;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_create(&spool, it_str("build"),
                                  it_str("it_test"), 1u, 0u, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(spool == NULL);

    sc_arena_destroy(&arena);
}

/*
 * 14. Target binding rules: the description is bound before the
 *     first append or not at all; a later binding (records
 *     already appended) and a NULL description are rejected.
 */
static void set_target_rules(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    const SC_TargetDesc *target;
    SC_Instruction record;

    target = it_target();
    SC_TEST_ASSERT(target != NULL);
    SC_TEST_ASSERT(it_create(&arena, &spool, false, 1u));

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_set_target(spool, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_set_target(NULL, target),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_set_target(spool, target),
        (uint64_t)SC_OK);

    /* Once any record exists the binding window is closed. */
    record = it_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(spool, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_set_target(spool, target),
        (uint64_t)SC_INVALID_ARGUMENT);

    it_destroy(spool, &arena);
}

/*
 * 15. Several spools may be live at once (the header contract):
 *     two spools over one scratch arena keep independent record
 *     counts and streams under interleaved appends.
 */
static void multiple_live_spools(void)
{
    SC_Arena arena;
    SC_Spool *first;
    SC_Spool *second;
    SC_Instruction record;
    SC_Instruction back;
    SC_Status status;

    SC_TEST_ASSERT(it_ensure_build_dir());
    SC_TEST_ASSERT(sc_arena_init(&arena, 0u, 0u) == SC_OK);

    status = sc_spool_create(&first, it_str("build"), it_str("one"),
                             1u, 0u, &arena);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_create(&second, it_str("build"), it_str("two"),
                             2u, 0u, &arena);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(first, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(second, &record),
                          (uint64_t)SC_OK);

    record = it_rr(SC_OP_MOV, (uint8_t)SC_RES_RAX, (uint8_t)SC_RES_RCX,
                   8u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(first, &record),
                          (uint64_t)SC_OK);

    record = it_rr(SC_OP_ADD, (uint8_t)SC_RES_RDX, (uint8_t)SC_RES_RBX,
                   8u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(second, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(sc_spool_count(first), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_count(second), 2u);

    status = sc_spool_read(first, 1u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_MOV);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].reg, (uint64_t)SC_RES_RAX);

    status = sc_spool_read(second, 1u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.opcode, SC_OP_ADD);
    SC_TEST_ASSERT_EQ_U64(back.operands[0].reg, (uint64_t)SC_RES_RDX);

    /* The identity stamp stays per spool. */
    status = sc_spool_read(first, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.aux, 1u);
    status = sc_spool_read(second, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.aux, 2u);

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(first),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(second),
                          (uint64_t)SC_OK);

    sc_spool_destroy(first);
    sc_spool_destroy(second);
    sc_arena_destroy(&arena);
}

/*
 * 16. Read argument validation and the NULL tolerant accessors of
 *     the header.
 */
static void read_and_null_helpers(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Instruction back;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(spool, &record),
                          (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_read(NULL, 0u, &back),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_read(spool, 0u, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_read(spool, 1u, &back),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_append(NULL, &record),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_spool_append(spool, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);

    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(NULL), 0u);

    it_destroy(spool, &arena);
}

/*
 * Locates one live spool's temporary file by its header identity:
 * scans "build" for the recognizable "scspool." prefix, opens each
 * candidate read only through the scstd file layer, and compares
 * the on disk SC_SpoolHeader's function_identity. The calling test
 * picks an identity no other fixture uses, so leftovers of other
 * suites cannot match. The spool keeps its own descriptor open;
 * opening the same file again is the POSIX sharing the tamper test
 * needs (its pwrite is visible to the spool's pread). path_out
 * receives the NUL terminated "build/<name>"; capacity must be at
 * least 300 bytes. False when no candidate carries the identity.
 */
static bool it_find_spool_by_identity(char *path_out, size_t capacity,
                                      uint64_t identity)
{
    static const char prefix[] = "scspool.";
    static const char dir[] = "build/";
    DIR *dir_stream;
    struct dirent *entry;
    size_t i;

    if (path_out == NULL || capacity < 300u) {
        return false;
    }
    dir_stream = opendir("build");
    if (dir_stream == NULL) {
        return false;
    }
    while ((entry = readdir(dir_stream)) != NULL) {
        SC_File file;
        SC_SpoolHeader header;
        SC_String path;
        size_t got = 0u;
        size_t used = 0u;
        bool matches = true;

        for (i = 0u; i + 1u < sizeof(prefix); ++i) {
            if (entry->d_name[i] != prefix[i]) {
                matches = false;
                break;
            }
        }
        if (!matches) {
            continue;
        }
        for (i = 0u; i + 1u < sizeof(dir); ++i) {
            path_out[used] = dir[i];
            ++used;
        }
        for (i = 0u; entry->d_name[i] != '\0' && used + 1u < capacity;
             ++i) {
            path_out[used] = entry->d_name[i];
            ++used;
        }
        path_out[used] = '\0';
        path.data = path_out;
        path.length = used;
        if (sc_file_open(&file, path, true, false, false, false) !=
            SC_OK) {
            continue;
        }
        if (sc_file_pread(&file, &header, sizeof header, 0u, &got) ==
                SC_OK &&
            got == sizeof header &&
            header.function_identity == identity) {
            sc_file_close(&file);
            closedir(dir_stream);
            return true;
        }
        sc_file_close(&file);
    }
    closedir(dir_stream);
    return false;
}

/*
 * 17. Memory operand format invariants (W5-R3 MOD-1, MOD-2): a
 *     symbol relocation rides only the RIP relative form, an index
 *     requires a base, and a scale requires an index. The accepted
 *     contrasts (RIP plus symbol, base plus index plus scale, base
 *     only, absolute displacement) still append.
 */
static void memory_operand_format_invariants(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Operand operand;
    SC_Status status;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    /* MOD-1: a symbol with the RIP flag clear would silently drop
     * the relocation at render time (the writer renders symbols
     * only in the RIP form). Both with a base ... */
    record = it_rec(SC_OP_MOV);
    record.operand_count = 1u;
    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = 8u;
    operand.base = (uint8_t)SC_RES_RBP;
    operand.value.memory.displacement = -8;
    operand.value.memory.symbol_id = 5u;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* ... and in the absolute displacement form. */
    operand.base = 0u;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* MOD-2: an index without a base ("[+rax*8]" has no
     * rendering). */
    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = 8u;
    operand.index = (uint8_t)SC_RES_RAX;
    operand.scale = 8u;
    operand.value.memory.displacement = 16;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* MOD-2: a scale without an index (the writer would drop
     * it). */
    operand.index = 0u;
    operand.base = (uint8_t)SC_RES_RBP;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* Nothing above may have been buffered. */
    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 0u);

    /* The accepted contrasts, in the same slot shape. */
    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = 8u;
    operand.flags = SC_OPERAND_MEM_RIP;
    operand.value.memory.symbol_id = 5u;
    operand.value.memory.displacement = 16;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    operand = (SC_Operand){0};
    operand.kind = SC_OPERAND_MEMORY;
    operand.width = 8u;
    operand.base = (uint8_t)SC_RES_RBP;
    operand.index = (uint8_t)SC_RES_RAX;
    operand.scale = 8u;
    operand.value.memory.displacement = 16;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    operand.index = 0u;
    operand.scale = 0u;
    operand.value.memory.displacement = -8;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    operand.base = 0u;
    operand.value.memory.displacement = 42;
    record.operands[0] = operand;
    status = sc_spool_append(spool, &record);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), 4u);

    it_destroy(spool, &arena);
}

/*
 * 18. Immediate range validation (W5-R3 MOD-6): the stored 64 bit
 *     value must be representable at the operand width, either
 *     zero extended (how unsigned folded constants are stored) or
 *     sign extended (signed constants; the two's complement
 *     truncation preserves the value). Every other pattern would
 *     be silently truncated by the writer and is rejected with the
 *     exact offending value.
 */
static void immediate_range_validation(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;
    SC_Status status;
    uint64_t accepted = 0u;
    uint64_t rejected = 0u;
    size_t i;

    static const struct {
        uint64_t value;
        uint8_t width;
        bool accepted;
    } cases[] = {
        /* Zero extended patterns, sign bit clear or set. */
        { UINT64_C(0x7F), 1u, true },
        { UINT64_C(0xFF), 1u, true },
        { UINT64_C(0xFFFF), 2u, true },
        { UINT64_C(0xEE6B2800), 4u, true }, /* unsigned 4000000000 */
        { UINT64_C(0xFFFFFFFF), 4u, true },
        { UINT64_C(0xDEADBEEFCAFEBABE), 8u, true },
        /* Sign extended negatives: the truncation is lossless. */
        { UINT64_C(0xFFFFFFFFFFFFFFFF), 1u, true }, /* -1 */
        { UINT64_C(0xFFFFFFFFFFFFFF80), 1u, true }, /* -128 */
        { UINT64_C(0xFFFFFFFFFFFFFFFF), 4u, true },
        /* Bits above the width that neither extension reproduces:
         * the writer would print the truncation, not the value. */
        { UINT64_C(0x100), 1u, false },
        { UINT64_C(0x1FF), 1u, false },
        { UINT64_C(0x10000), 2u, false },
        { UINT64_C(0x100000000), 4u, false },
        { UINT64_C(0x123456789), 4u, false },
        /* High bits all ones but the width's sign bit clear: the
         * ones are lost in the truncation, so the pattern is not a
         * sign extended value at this width. */
        { UINT64_C(0xFFFFFFFFFFFFFF00), 1u, false },
        { UINT64_C(0xFFFFFFFF00000100), 4u, false },
    };

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        record = it_rec(SC_OP_MOV);
        record.operand_count = 2u;
        record.operands[0] = it_reg_operand((uint8_t)SC_RES_RAX, 8u);
        record.operands[1] = it_imm_operand(cases[i].value,
                                            cases[i].width);
        status = sc_spool_append(spool, &record);
        if (cases[i].accepted) {
            SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
            ++accepted;
        } else {
            SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                                  (uint64_t)SC_INVALID_ARGUMENT);
            ++rejected;
        }
    }

    SC_TEST_ASSERT_EQ_U64(sc_spool_count(spool), accepted);
    SC_TEST_ASSERT_EQ_U64(rejected, 7u);

    it_destroy(spool, &arena);
}

/*
 * 19. Header identity validation (W5-R3 MINOR-4): the on disk
 *     header must carry the spool's own function identity. Two
 *     live spools with different identities and the same
 *     fingerprint read back their own streams, and a tampered
 *     identity byte (a direct pwrite on the located temporary
 *     file, the only name channel the tests have) fails every
 *     later read with SC_CORRUPT_DATA.
 */
static void header_identity_validated(void)
{
    SC_Arena arena_one;
    SC_Arena arena_two;
    SC_Spool *first;
    SC_Spool *second;
    SC_Spool *victim;
    SC_Instruction record;
    SC_Instruction back;
    SC_Status status;
    const SC_TargetDesc *target;
    char path[512];
    SC_File handle;
    const char tamper = 0x11;
    const uint64_t unique = UINT64_C(0x1234567890ABCDEF);

    target = it_target();
    SC_TEST_ASSERT(target != NULL);

    /* Two simultaneously live spools, one fingerprint, different
     * identities: each read validates its own header. */
    SC_TEST_ASSERT(it_create(&arena_one, &first, true,
                             UINT64_C(0xA1A1A1A1A1A1A1A1)));
    SC_TEST_ASSERT(it_create(&arena_two, &second, true,
                             UINT64_C(0xB2B2B2B2B2B2B2B2)));
    record = it_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(first, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(second, &record),
                          (uint64_t)SC_OK);
    status = sc_spool_read(first, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.aux, 0xA1A1A1A1u);
    status = sc_spool_read(second, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(back.aux, 0xB2B2B2B2u);
    it_destroy(first, &arena_one);
    it_destroy(second, &arena_two);

    /* The tamper: locate the victim's file by its identity (no
     * path accessor exists; the directory scan is the channel),
     * then rewrite one identity byte under the spool. */
    SC_TEST_ASSERT(it_create(&arena_one, &victim, true, unique));
    record = it_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(victim, &record),
                          (uint64_t)SC_OK);
    status = sc_spool_read(victim, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    SC_TEST_ASSERT(it_find_spool_by_identity(path, sizeof path,
                                             unique));
    {
        SC_String path_str;

        path_str.data = path;
        path_str.length = 0u;
        while (path[path_str.length] != '\0') {
            ++path_str.length;
        }
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)sc_file_open(&handle, path_str, true, true,
                                   false, false),
            (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)sc_file_pwrite(
                &handle, &tamper, 1u,
                (uint64_t)offsetof(SC_SpoolHeader, function_identity),
                NULL),
            (uint64_t)SC_OK);
        sc_file_close(&handle);
    }

    status = sc_spool_read(victim, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_CORRUPT_DATA);
    /* The failed validation poisoned the spool: a retry fails the
     * same way through the latched state. */
    status = sc_spool_read(victim, 0u, &back);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_IO_ERROR);

    it_destroy(victim, &arena_one);
}

/*
 * 20. The finalized accessor (W5-R3 MINOR-5): false for NULL and
 *     any spool before finalize, true after a successful finalize,
 *     and unchanged by the idempotent second finalize. The writer
 *     rejection itself is covered in tests/backend/assembly_test.c.
 */
static void finalized_accessor(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Instruction record;

    SC_TEST_ASSERT(!sc_spool_finalized(NULL));

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));
    SC_TEST_ASSERT(!sc_spool_finalized(spool));

    record = it_rec(SC_OP_FUNCTION_BEGIN);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_append(spool, &record),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(!sc_spool_finalized(spool));

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_spool_finalized(spool));

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_spool_finalize(spool),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT(sc_spool_finalized(spool));

    it_destroy(spool, &arena);
}

/*
 * 21. Spill slot operands require a live slot (W5-R3 MINOR-7): a
 *     released slot is rejected (its bytes may already serve
 *     another value), and the reused id builds an operand again.
 */
static void spill_slot_operand_requires_live(void)
{
    SC_Arena arena;
    SC_Spool *spool;
    SC_Operand operand;
    SC_Status status;
    uint32_t slot;

    SC_TEST_ASSERT(it_create(&arena, &spool, true, 1u));

    status = sc_spool_spill_slot_alloc(spool, 8u, &slot);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    status = sc_spool_spill_slot_operand(spool, slot, 8u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);

    sc_spool_spill_slot_release(spool, slot);
    status = sc_spool_spill_slot_operand(spool, slot, 8u, &operand);
    SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                          (uint64_t)SC_INVALID_ARGUMENT);

    /* The free list reuses the id; live again, the operand
     * builds. */
    {
        uint32_t again = 0u;

        status = sc_spool_spill_slot_alloc(spool, 8u, &again);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        SC_TEST_ASSERT_EQ_U64(again, slot);
        status = sc_spool_spill_slot_operand(spool, again, 8u,
                                             &operand);
        SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
    }

    it_destroy(spool, &arena);
}

/* ---- table ------------------------------------------------------------- */

const SC_Test sc_instruction_test_table[] = {
    { "instruction/create_append_read_roundtrip",
      create_append_read_roundtrip },
    { "instruction/begin_identity_stamp", begin_identity_stamp },
    { "instruction/rewrite_readback_and_rules",
      rewrite_readback_and_rules },
    { "instruction/append_rejects_bad_opcodes",
      append_rejects_bad_opcodes },
    { "instruction/append_rejects_operand_shapes",
      append_rejects_operand_shapes },
    { "instruction/structural_order_rules", structural_order_rules },
    { "instruction/label_lifecycle_ok", label_lifecycle_ok },
    { "instruction/label_failures", label_failures },
    { "instruction/spill_slot_counters", spill_slot_counters },
    { "instruction/spill_slot_operand_fields",
      spill_slot_operand_fields },
    { "instruction/stats_counters", stats_counters },
    { "instruction/destroy_unlinks_temp_file",
      destroy_unlinks_temp_file },
    { "instruction/create_failure_paths", create_failure_paths },
    { "instruction/set_target_rules", set_target_rules },
    { "instruction/multiple_live_spools", multiple_live_spools },
    { "instruction/read_and_null_helpers", read_and_null_helpers },
    { "instruction/memory_operand_format_invariants",
      memory_operand_format_invariants },
    { "instruction/immediate_range_validation",
      immediate_range_validation },
    { "instruction/header_identity_validated",
      header_identity_validated },
    { "instruction/finalized_accessor", finalized_accessor },
    { "instruction/spill_slot_operand_requires_live",
      spill_slot_operand_requires_live },
};

const size_t sc_instruction_test_table_count =
    sizeof(sc_instruction_test_table) /
    sizeof(sc_instruction_test_table[0]);
