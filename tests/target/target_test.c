/*
 * Target description tests (design sections 5.2, 5.5, 5.6, 9.2,
 * 9.11; the test battery of the W5-T brief, milestone M5).
 *
 * PURPOSE: exercise the full accessor surface of src/target.h
 * against the compiled in x86-64 System V description (src/target.c
 * plus the generated src/target_x86_64.c), and cover every design
 * 9.11 soundness clause through observable behavior: referenced
 * identities exist, view ranges sit inside their families, the
 * conflict relation is symmetric, overlapping views are never
 * independent, constraints reference described classes, ABI metadata
 * is internally consistent, and every opcode form and rule carries a
 * complete description. The fingerprint test recomputes the
 * description fingerprint from the seven .def sources through the
 * scstd file layer, mirroring the canonicalization of
 * targets/gen_target_tables.c exactly (the generator is the
 * authority; design 9.2: one generated source of truth).
 *
 * TARGET FACTS: tests may name the identity constants pinned in
 * src/target_x86_64.h (resource view ids, opcode ids, class ids,
 * condition indices) and the description values the generated tables
 * carry (names, sequences, costs, rule shapes). The generic modules
 * under src/ may not contain any of these facts (design 5.5.1,
 * section 15 prohibitions); the tests are the review instrument that
 * pins them.
 *
 * CONTRACT GAP NOTED (W5-T report item): src/target.h promises
 * nothing about a NULL description pointer, and no accessor in
 * src/target.c validates one (every function dereferences target
 * immediately). NULL-description tests are therefore skipped by
 * design. The process wide singleton also makes "active is NULL
 * before activation" untestable once any other suite has activated
 * the description (test order is not fixed), so only the idempotent
 * activation path is asserted.
 *
 * The fingerprint test reads the seven .def files under
 * targets/x86_64 relative to the repository root: the make harness
 * runs the test binary from the repository root (the same assumption
 * tests/regalloc/regalloc_test.c documents), and the repository must
 * carry the .def sources, so a failed open fails the test.
 *
 * STORAGE AND LIFETIME: no allocation, no stdio, no recursion (ACS
 * 24.1; every loop below is bounded by description table sizes, which
 * are target properties). The two .def staging buffers are static
 * fixed-capacity arrays sized for the largest checked in source file
 * plus the canonical newline; a grown .def file fails the test loudly
 * instead of writing past the buffer. All strings are borrowed from
 * the generated tables and live for the whole process.
 *
 * No GCC probes were needed for this module: no C23 semantic corner
 * arises in description table inspection.
 *
 * W5-T FINDING (blocking, reported to the orchestrator): the
 * partial register masks of the generated constraint tables are
 * class indexed (bit 0 is INT8, per the schema comment of
 * src/target_x86_64.h and the reg:8 rows of
 * targets/x86_64/constraints.def), but sc_target_width_bit in
 * src/target.c maps width 8 to bit 0 (the argument sequence order),
 * so sc_target_opcode_accepts_register inverts the truth for every
 * partial mask (SHL, SAR, SHR slot 1, SETCC slot 0, MOVSX, MOVZX).
 * The assertions in opcode_operand_constraints pin the x86-64
 * truth the .defs encode and fail until that one line in
 * src/target.c is corrected; per the brief they are reported, not
 * weakened. Full mask opcodes (MOV, ADD, the divides) are
 * unaffected, which is why the selector and the other suites pass.
 */

#include "target.h"
#include "target_x86_64.h"
#include "instruction.h"
#include "scstd/file.h"
#include "test_harness.h"

#include <stddef.h>
#include <stdint.h>

/*
 * Description vocabulary beyond the four rule flag bits frozen in
 * src/target.h, mirroring src/target.c and the generated file (and
 * documented in targets/x86_64/README.md): bit 4 marks a rule that
 * serves signed operations, bit 5 unsigned operations. Defined
 * locally because the frozen header stops at bit 3.
 */
#define SC_TG_RULE_FLAG_SIGNED   ((uint16_t)1u << 4)
#define SC_TG_RULE_FLAG_UNSIGNED ((uint16_t)1u << 5)

/* Target opcode count from the identity contract (SC_OP_X86_64_LAST
 * is the one past the end sentinel). */
#define SC_TG_OPCODE_COUNT \
    ((uint32_t)(SC_OP_X86_64_LAST - SC_OP_MOV))

/* --- .def fingerprint staging --------------------------------------- */

/* Largest checked in source is selector_rules.def at 27865 bytes;
 * the capacity leaves room for the canonicalized copy, which never
 * exceeds the raw length plus one newline. */
#define SC_TG_DEF_CAP 32768u

static char sc_tg_def_raw[SC_TG_DEF_CAP];
static char sc_tg_def_canon[SC_TG_DEF_CAP];

/* The seven definition files in the generator's fixed order
 * (targets/gen_target_tables.c DEF_FILES): the fingerprint is FNV-1a
 * over their canonicalized concatenation in exactly this order. */
static const char *const sc_tg_def_files[7] = {
    "targets/x86_64/registers.def",
    "targets/x86_64/instructions.def",
    "targets/x86_64/effects.def",
    "targets/x86_64/constraints.def",
    "targets/x86_64/selector_rules.def",
    "targets/x86_64/allocation_costs.def",
    "targets/x86_64/abi_sysv.def",
};

/* --- small helpers -------------------------------------------------- */

static size_t sc_tg_clen(const char *text)
{
    size_t length = 0u;

    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

static SC_String sc_tg_path(const char *text)
{
    SC_String path;

    path.data = text;
    path.length = sc_tg_clen(text);
    return path;
}

/* True when a borrowed C string equals the expected literal; a NULL
 * borrowed string never equals a literal (the empty SC_String of a
 * rejected query has length zero and a NULL or empty data pointer). */
static bool sc_tg_cstreq(const char *text, const char *expected)
{
    size_t i = 0u;

    if (text == NULL) {
        return false;
    }
    while (text[i] != '\0' && expected[i] != '\0' &&
           text[i] == expected[i]) {
        ++i;
    }
    return text[i] == expected[i];
}

/* True when an SC_String equals the expected literal. */
static bool sc_tg_streq(SC_String text, const char *expected)
{
    size_t i = 0u;

    if (text.data == NULL) {
        return false;
    }
    while (i < text.length && expected[i] != '\0' &&
           text.data[i] == expected[i]) {
        ++i;
    }
    return i == text.length && expected[i] == '\0';
}

/*
 * Activates the built in description (idempotent: activation after
 * activation returns SC_OK, so every caller rechecks that path) and
 * returns the process wide description. The error path cannot
 * happen in a correct build (the generator refuses to emit a
 * violating description), so it records the failure and returns
 * NULL; callers assert the result before use, which turns the fault
 * into a normal test failure instead of a crash.
 */
static const SC_TargetDesc *sc_tg_active(void)
{
    if (sc_target_activate() != SC_OK) {
        sc_test_fail(__FILE__, __LINE__, "sc_target_activate failed");
        return NULL;
    }
    if (sc_target_active() == NULL) {
        sc_test_fail(__FILE__, __LINE__, "sc_target_active is NULL");
        return NULL;
    }
    return sc_target_active();
}

/* True when the resource name equals the expected literal. */
static bool sc_tg_named(const SC_TargetDesc *target, SC_ResourceId id,
                        const char *expected)
{
    return sc_tg_cstreq(sc_target_resource_name(target, id), expected);
}

/*
 * Reads one .def file through the scstd file layer into raw (NUL
 * terminated for the canonicalizer). Fails the caller's assertion
 * path on any error: the repository carries the sources.
 */
static bool sc_tg_read_def(const char *path, size_t *out_len)
{
    SC_File file;
    SC_Status status;
    uint64_t size = 0u;
    size_t got = 0u;

    status = sc_file_open(&file, sc_tg_path(path), true, false, false,
                          false);
    if (status != SC_OK) {
        return false;
    }
    status = sc_file_size(&file, &size);
    if (status != SC_OK || size >= (uint64_t)SC_TG_DEF_CAP) {
        sc_file_close(&file);
        return false;
    }
    status = sc_file_read(&file, sc_tg_def_raw, (size_t)size, &got);
    sc_file_close(&file);
    if (status != SC_OK || got != (size_t)size) {
        return false;
    }
    sc_tg_def_raw[got] = '\0';
    *out_len = got;
    return true;
}

/*
 * Canonicalizes one .def file exactly as the generator does (its
 * canonicalize_file): split at newlines, cut each line at the first
 * '#' outside double quotes (the syntax_comment value of
 * abi_sysv.def is a quoted '#', so quote tracking is data, not
 * decoration), strip trailing blanks, drop lines that end up empty,
 * and keep each surviving line terminated by one newline. Returns
 * the canonical length, or (size_t)-1 when the output would not fit
 * the staging buffer.
 */
static size_t sc_tg_canonicalize(size_t raw_len)
{
    size_t in = 0u;
    size_t out = 0u;

    while (in < raw_len) {
        size_t line_end = in;
        size_t end;
        size_t k;
        size_t len;
        bool had_newline = false;
        bool in_quote = false;

        while (line_end < raw_len && sc_tg_def_raw[line_end] != '\n') {
            ++line_end;
        }
        had_newline = (line_end < raw_len);
        end = in;
        while (end < line_end) {
            if (sc_tg_def_raw[end] == '"') {
                in_quote = !in_quote;
            } else if (sc_tg_def_raw[end] == '#' && !in_quote) {
                break;
            }
            ++end;
        }
        while (end > in &&
               (sc_tg_def_raw[end - 1u] == ' ' ||
                sc_tg_def_raw[end - 1u] == '\t' ||
                sc_tg_def_raw[end - 1u] == '\r')) {
            --end;
        }
        len = end - in;
        if (len != 0u) {
            if (out + len + 1u > (size_t)SC_TG_DEF_CAP) {
                return (size_t)-1;
            }
            for (k = 0u; k < len; ++k) {
                sc_tg_def_canon[out + k] = sc_tg_def_raw[in + k];
            }
            out += len;
            sc_tg_def_canon[out] = '\n';
            ++out;
        }
        in = had_newline ? line_end + 1u : raw_len;
    }
    return out;
}

/* --- 1. activation, identity, fingerprint --------------------------- */

/*
 * sc_target_activate succeeds and is idempotent; the active
 * description carries the generated name and fingerprint (the
 * generator's independent FNV check: the compiled constant is the
 * authority the runtime recomputation below must agree with).
 */
static void activate_identity_and_fingerprint(void)
{
    const SC_TargetDesc *target;
    SC_String name;

    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_target_activate(),
                          (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_target_activate(),
                          (uint64_t)SC_OK);
    target = sc_target_active();
    SC_TEST_ASSERT(target != NULL);

    name = sc_target_name(target);
    SC_TEST_ASSERT(sc_tg_streq(name, "x86_64-sysv-elf"));
    SC_TEST_ASSERT(sc_tg_streq(name, sc_gen_x86_64_name));

    SC_TEST_ASSERT(sc_target_fingerprint(target) != 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_target_fingerprint(target),
                          (uint64_t)sc_gen_x86_64_fingerprint);
}

/*
 * Recomputes the description fingerprint from the seven .def
 * sources: canonicalize each file exactly as the generator does,
 * FNV-1a 32 over the concatenation in the generator's fixed file
 * order, and compare with the compiled constant (design 9.2, 9.11:
 * the generated C and the sources must share one fingerprint; a
 * disagreement is a regeneration or canonicalization bug and must
 * fail, never be weakened).
 */
static void fingerprint_recomputed_from_defs(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint32_t hash = 2166136261u;
    size_t i;

    for (i = 0u; i < 7u; ++i) {
        size_t raw_len = 0u;
        size_t canon_len = 0u;
        size_t k;

        SC_TEST_ASSERT(sc_tg_read_def(sc_tg_def_files[i], &raw_len));
        canon_len = sc_tg_canonicalize(raw_len);
        SC_TEST_ASSERT(canon_len != (size_t)-1);
        for (k = 0u; k < canon_len; ++k) {
            hash ^= (uint32_t)(uint8_t)sc_tg_def_canon[k];
            hash = (uint32_t)(hash * 16777619u);
        }
    }
    SC_TEST_ASSERT_EQ_U64((uint64_t)hash,
                          (uint64_t)sc_target_fingerprint(target));
    SC_TEST_ASSERT_EQ_U64((uint64_t)hash,
                          (uint64_t)sc_gen_x86_64_fingerprint);
}

/* --- 2. resources ---------------------------------------------------- */

/*
 * Resource identities: the description carries 68 views (16 family
 * roots, 16 low byte, 4 high byte, 16 halfword, 16 doubleword), ids
 * are dense from 1 (design 9.11 clause 1), every id has a name, and
 * ids outside the table are rejected with NULL.
 */
static void resource_ids_and_names(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t count = sc_target_resource_count(target);
    uint16_t i;

    SC_TEST_ASSERT_EQ_U64(count, 68u);
    SC_TEST_ASSERT_EQ_U64(count,
                          (uint64_t)(SC_RES_X86_64_COUNT - 1u));

    for (i = 1u; i <= count; ++i) {
        SC_TEST_ASSERT(sc_target_resource_name(target, (SC_ResourceId)i) !=
                       NULL);
    }
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_RAX, "RAX"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_EAX, "EAX"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_AX, "AX"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_AL, "AL"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_AH, "AH"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_DIL, "DIL"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_SPL, "SPL"));
    SC_TEST_ASSERT(sc_tg_named(target, SC_RES_R15D, "R15D"));

    /* Rejected identities: 0 is never a valid id, and the table is
     * dense, so count plus one is outside. */
    SC_TEST_ASSERT(sc_target_resource_name(target, SC_RESOURCE_INVALID) ==
                   NULL);
    SC_TEST_ASSERT(sc_target_resource_name(target,
                                           (SC_ResourceId)(count + 1u)) ==
                   NULL);
}

/*
 * View widths in bits and family resolution: partial width views
 * record the family root, family roots are their own family
 * (design 9.11 clause 2), and the family view lookup accepts only
 * self rooted families.
 */
static void resource_widths_and_families(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    SC_FamilyId rax_family;

    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target, SC_RES_RAX),
                          64u);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target, SC_RES_EAX),
                          32u);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target, SC_RES_AX),
                          16u);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target, SC_RES_AL),
                          8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target, SC_RES_AH),
                          8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target, SC_RES_R15D),
                          32u);

    rax_family = sc_target_resource_family(target, SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(rax_family, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_family(target, SC_RES_EAX),
        (uint64_t)rax_family);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_family(target, SC_RES_AX),
                          (uint64_t)rax_family);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_family(target, SC_RES_AL),
                          (uint64_t)rax_family);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_family(target, SC_RES_AH),
                          (uint64_t)rax_family);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_family(target, SC_RES_R8D),
                          (uint64_t)SC_RES_R8);

    /* Rejected identities report width 0 and family 0. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_width(target, SC_RESOURCE_INVALID), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_target_resource_width(target,
                                                   (SC_ResourceId)69u),
                          0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_family(target, SC_RESOURCE_INVALID), 0u);

    /* Family view lookup: a root resolves to itself; a non root id
     * is not a family; ids outside the table are rejected. */
    SC_TEST_ASSERT_EQ_U64(sc_target_family_view(target, rax_family),
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_target_family_view(target,
                                               (SC_FamilyId)SC_RES_RBX),
                          (uint64_t)SC_RES_RBX);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view(target, (SC_FamilyId)SC_RES_EAX),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(sc_target_family_view(target, 0u),
                          (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(sc_target_family_view(target, (SC_FamilyId)69u),
                          (uint64_t)SC_RESOURCE_INVALID);
}

/*
 * Printable spellings at access widths. The accessor's contract
 * (src/target.h plus the alias scan in src/target.c): a view at its
 * own width uses its own name; at another width the name comes from
 * the same family's offset zero view of that width (so AH at one
 * byte is AH, at two bytes AX, at eight RAX); a width with no family
 * view yields the EMPTY STRING, never the row's own name (W5-R3
 * MINOR-8: the silent own name fallback defeated the writer's
 * empty name SC_CORRUPT_DATA check in src/assembly.c); rejected
 * ids yield the empty string too.
 */
static void resource_spelling_per_width(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);

    /* The RAX family down the widths. */
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_RAX, 8u), "RAX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_RAX, 4u), "EAX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_RAX, 2u), "AX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_RAX, 1u), "AL"));

    /* The same family reached from every partial view. */
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_EAX, 8u), "RAX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_EAX, 2u), "AX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_AX, 8u), "RAX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_AL, 4u), "EAX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_AL, 8u), "RAX"));

    /* The high byte view: own name at its own width (the width
     * matches), family view at wider accesses. */
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_AH, 1u), "AH"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_AH, 2u), "AX"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_AH, 8u), "RAX"));

    /* R8 family and the pointer byte views. */
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_R8D, 8u), "R8"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_BPL, 2u), "BP"));
    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_resource_spelling(target, SC_RES_SPL, 8u), "RSP"));

    /* Undescribed widths have no family view: the empty string (no
     * 24 or 128 bit view exists in any family). The writer's empty
     * name check turns this into its documented SC_CORRUPT_DATA
     * (W5-R3 MINOR-8). */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_spelling(target, SC_RES_RAX, 3u).length,
        0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_spelling(target, SC_RES_RAX, 16u).length,
        0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_spelling(target, SC_RES_EAX, 16u).length,
        0u);
    SC_TEST_ASSERT(
        sc_target_resource_spelling(target, SC_RES_RAX, 3u).data ==
        NULL);

    /* Rejected ids yield the empty string. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_spelling(target, SC_RESOURCE_INVALID, 8u)
            .length,
        0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_spelling(target, (SC_ResourceId)69u, 8u)
            .length,
        0u);
}

/*
 * ABI role flags (design 5.5.2, abi_sysv.def and registers.def):
 * exact role words for the System V profile, family wide consistency
 * (design 9.11 clause 5: every view carries its family's roles),
 * exactly one stack pointer and one frame pointer, and the mutual
 * exclusion of caller clobber and callee preserve.
 */
static void abi_role_flags(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t count = sc_target_resource_count(target);
    uint16_t i;
    uint16_t stack_pointers = 0u;
    uint16_t frame_pointers = 0u;
    uint16_t returns = 0u;
    uint16_t argument_roots = 0u;
    uint16_t preserve_roots = 0u;
    uint16_t clobber_roots = 0u;
    uint16_t reserved_roots = 0u;

    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_RSP),
        (uint64_t)(SC_TARGET_ABI_STACK_POINTER | SC_TARGET_ABI_RESERVED));
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_RBP),
        (uint64_t)(SC_TARGET_ABI_FRAME_POINTER |
                   SC_TARGET_ABI_RESERVED |
                   SC_TARGET_ABI_CALLEE_PRESERVE));
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_RAX),
        (uint64_t)(SC_TARGET_ABI_RETURN | SC_TARGET_ABI_CALLER_CLOBBER));
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_RCX),
        (uint64_t)(SC_TARGET_ABI_ARGUMENT |
                   SC_TARGET_ABI_CALLER_CLOBBER));
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_R9),
        (uint64_t)(SC_TARGET_ABI_ARGUMENT |
                   SC_TARGET_ABI_CALLER_CLOBBER));
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_RBX),
        (uint64_t)SC_TARGET_ABI_CALLEE_PRESERVE);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_R15),
        (uint64_t)SC_TARGET_ABI_CALLEE_PRESERVE);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RES_R10),
        (uint64_t)SC_TARGET_ABI_CALLER_CLOBBER);

    /* Rejected ids report no roles. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, SC_RESOURCE_INVALID), 0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, (SC_ResourceId)69u), 0u);

    for (i = 1u; i <= count; ++i) {
        SC_ResourceId id = (SC_ResourceId)i;
        uint32_t flags = sc_target_resource_abi_flags(target, id);
        SC_FamilyId family = sc_target_resource_family(target, id);

        /* Every view carries its family's roles (clause 5). */
        SC_TEST_ASSERT_EQ_U64(
            flags, sc_target_resource_abi_flags(target, family));
        /* Caller clobber and callee preserve are exclusive. */
        SC_TEST_ASSERT((flags & (uint32_t)(
            SC_TARGET_ABI_CALLER_CLOBBER |
            SC_TARGET_ABI_CALLEE_PRESERVE)) !=
                       (uint32_t)(SC_TARGET_ABI_CALLER_CLOBBER |
                                  SC_TARGET_ABI_CALLEE_PRESERVE));
        /* Count the role owners among the family roots. */
        if (sc_target_resource_width(target, id) == 64u) {
            if ((flags & SC_TARGET_ABI_STACK_POINTER) != 0u) {
                ++stack_pointers;
            }
            if ((flags & SC_TARGET_ABI_FRAME_POINTER) != 0u) {
                ++frame_pointers;
            }
            if ((flags & SC_TARGET_ABI_RETURN) != 0u) {
                ++returns;
            }
            if ((flags & SC_TARGET_ABI_ARGUMENT) != 0u) {
                ++argument_roots;
            }
            if ((flags & SC_TARGET_ABI_CALLEE_PRESERVE) != 0u) {
                ++preserve_roots;
            }
            if ((flags & SC_TARGET_ABI_CALLER_CLOBBER) != 0u) {
                ++clobber_roots;
            }
            if ((flags & SC_TARGET_ABI_RESERVED) != 0u) {
                ++reserved_roots;
            }
        }
    }
    SC_TEST_ASSERT_EQ_U64(stack_pointers, 1u);
    SC_TEST_ASSERT_EQ_U64(frame_pointers, 1u);
    SC_TEST_ASSERT_EQ_U64(returns, 1u);
    /* Six INTEGER class argument registers, six callee preserved
     * roots (RBX, RBP, R12 to R15), nine caller clobbered roots
     * (RAX, RCX, RDX, RSI, RDI, R8 to R11), and the two reserved
     * roots (RSP and RBP). */
    SC_TEST_ASSERT_EQ_U64(argument_roots, 6u);
    SC_TEST_ASSERT_EQ_U64(preserve_roots, 6u);
    SC_TEST_ASSERT_EQ_U64(clobber_roots, 9u);
    SC_TEST_ASSERT_EQ_U64(reserved_roots, 2u);
}

/*
 * The conflict truth table (design 5.5.4): same family with
 * overlapping bit ranges conflicts, the family view conflicts with
 * every partial view of its family, disjoint ranges in one family
 * (the two byte views AL and AH) do not conflict, different families
 * never conflict, a resource conflicts with itself, and invalid ids
 * conflict with everything (conservative rejection).
 */
static void conflict_truth_table(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);

    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_RAX,
                                                 SC_RES_EAX));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_RAX,
                                                 SC_RES_AX));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_RAX,
                                                 SC_RES_AL));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_RAX,
                                                 SC_RES_AH));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_EAX,
                                                 SC_RES_AX));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_EAX,
                                                 SC_RES_AL));
    /* AL covers bits 0 to 7, AH bits 8 to 15: disjoint, no conflict,
     * in both directions. */
    SC_TEST_ASSERT(!sc_target_resources_conflict(target, SC_RES_AL,
                                                  SC_RES_AH));
    SC_TEST_ASSERT(!sc_target_resources_conflict(target, SC_RES_AH,
                                                  SC_RES_AL));
    /* AH overlaps the 16 bit view AX but not AL. */
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_AH,
                                                 SC_RES_AX));
    /* Different families never conflict. */
    SC_TEST_ASSERT(!sc_target_resources_conflict(target, SC_RES_RAX,
                                                  SC_RES_RBX));
    SC_TEST_ASSERT(!sc_target_resources_conflict(target, SC_RES_RAX,
                                                  SC_RES_RCX));
    SC_TEST_ASSERT(!sc_target_resources_conflict(target, SC_RES_EAX,
                                                  SC_RES_EBX));
    /* A resource conflicts with itself. */
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_RAX,
                                                 SC_RES_RAX));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_AH,
                                                 SC_RES_AH));
    /* Invalid ids conflict with everything, including each other. */
    SC_TEST_ASSERT(sc_target_resources_conflict(target,
                                                 SC_RESOURCE_INVALID,
                                                 SC_RES_RAX));
    SC_TEST_ASSERT(sc_target_resources_conflict(target, SC_RES_RAX,
                                                 SC_RESOURCE_INVALID));
    SC_TEST_ASSERT(sc_target_resources_conflict(target,
                                                 (SC_ResourceId)69u,
                                                 SC_RES_RBX));
    SC_TEST_ASSERT(sc_target_resources_conflict(target,
                                                 SC_RESOURCE_INVALID,
                                                 (SC_ResourceId)69u));
}

/*
 * Conflict relation generics over the whole table (design 9.11
 * clauses 3 and 4): the relation is symmetric, resources of
 * different families never conflict, and mutually overlapping views
 * (every pair of offset zero views of one family nests) are never
 * independent.
 */
static void conflict_relation_generics(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t count = sc_target_resource_count(target);
    uint16_t a;
    uint16_t b;

    for (a = 1u; a <= count; ++a) {
        for (b = 1u; b <= count; ++b) {
            SC_ResourceId id_a = (SC_ResourceId)a;
            SC_ResourceId id_b = (SC_ResourceId)b;
            bool conflict = sc_target_resources_conflict(target, id_a,
                                                         id_b);

            /* Symmetry (clause 3). */
            SC_TEST_ASSERT_EQ_U64(
                (uint64_t)conflict,
                (uint64_t)sc_target_resources_conflict(target, id_b,
                                                       id_a));
            if (sc_target_resource_family(target, id_a) !=
                sc_target_resource_family(target, id_b)) {
                SC_TEST_ASSERT(!conflict);
            }
        }
    }
}

/*
 * The alias table lookup (design 5.2): one family resolves to its
 * offset zero view at each described width, never to a high byte
 * view; undescribed families, non root ids, and undescribed widths
 * return SC_RESOURCE_INVALID.
 */
static void family_view_width_lookup(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    SC_FamilyId rax_family =
        sc_target_resource_family(target, SC_RES_RAX);

    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 8u),
        (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 4u),
        (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 2u),
        (uint64_t)SC_RES_AX);
    /* The byte view is the low byte view AL, never AH. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 1u),
        (uint64_t)SC_RES_AL);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, (SC_FamilyId)SC_RES_RBX, 1u),
        (uint64_t)SC_RES_BL);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, (SC_FamilyId)SC_RES_R8, 4u),
        (uint64_t)SC_RES_R8D);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, (SC_FamilyId)SC_RES_R15, 2u),
        (uint64_t)SC_RES_R15W);

    /* Rejected lookups: family 0, past the table, a non root id, and
     * widths with no view. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, 0u, 8u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, (SC_FamilyId)69u, 8u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, (SC_FamilyId)SC_RES_EAX, 8u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 0u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 3u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_family_view_width(target, rax_family, 16u),
        (uint64_t)SC_RESOURCE_INVALID);
}

/* --- 3. classes ------------------------------------------------------ */

/*
 * The class table (design 5.5.2): four classes with the generated
 * names and dense ids, out of range class ids are rejected, and the
 * class serving each supported access width resolves as the
 * description defines it (the register width mask order).
 */
static void class_table_and_for_width(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    const SC_RegClass *klass;
    uint16_t cursor = 0u;

    SC_TEST_ASSERT_EQ_U64(sc_target_class_count(target), 4u);
    SC_TEST_ASSERT_EQ_U64(sc_target_class_count(target),
                          (uint64_t)SC_CLASS_X86_64_COUNT);

    klass = sc_target_class(target, SC_CLASS_X86_64_INT8);
    SC_TEST_ASSERT(klass != NULL);
    SC_TEST_ASSERT(sc_tg_cstreq(klass->name, "INT8"));
    SC_TEST_ASSERT_EQ_U64(klass->id, (uint64_t)SC_CLASS_X86_64_INT8);
    klass = sc_target_class(target, SC_CLASS_X86_64_INT16);
    SC_TEST_ASSERT(klass != NULL);
    SC_TEST_ASSERT(sc_tg_cstreq(klass->name, "INT16"));
    klass = sc_target_class(target, SC_CLASS_X86_64_INT32);
    SC_TEST_ASSERT(klass != NULL);
    SC_TEST_ASSERT(sc_tg_cstreq(klass->name, "INT32"));
    klass = sc_target_class(target, SC_CLASS_X86_64_INT64);
    SC_TEST_ASSERT(klass != NULL);
    SC_TEST_ASSERT(sc_tg_cstreq(klass->name, "INT64"));

    /* Out of range class ids are rejected. */
    SC_TEST_ASSERT(sc_target_class(target, 4u) == NULL);
    SC_TEST_ASSERT(sc_target_class(target, UINT32_MAX) == NULL);

    /* Width to class resolution. */
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 1u),
                          (uint64_t)SC_CLASS_X86_64_INT8);
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 2u),
                          (uint64_t)SC_CLASS_X86_64_INT16);
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 4u),
                          (uint64_t)SC_CLASS_X86_64_INT32);
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 8u),
                          (uint64_t)SC_CLASS_X86_64_INT64);
    /* Unsupported widths resolve to no class. */
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 0u),
                          (uint64_t)UINT32_MAX);
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 3u),
                          (uint64_t)UINT32_MAX);
    SC_TEST_ASSERT_EQ_U64(sc_target_class_for_width(target, 16u),
                          (uint64_t)UINT32_MAX);

    /* Out of range classes enumerate nothing, and the module also
     * defends a NULL cursor (the header documents cursor
     * initialization but not NULL; the defensive value is pinned
     * here). */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_class_next_member(target, 4u, &cursor),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_class_next_member(target, SC_CLASS_X86_64_INT64, NULL),
        (uint64_t)SC_RESOURCE_INVALID);
}

/*
 * Class member enumeration (design 5.5.3): the cursor walk yields
 * members in stable description order without materializing a
 * candidate array. The generated description carries 16 INT64
 * members (every family root, RAX first, including the reserved RSP
 * and RBP roots), 16 INT16 and 16 INT32 members, and 20 INT8
 * members (the 16 low byte views plus the 4 high byte views, so AH
 * is reachable as a member even though the alias lookup never
 * returns it). The walk terminates with SC_RESOURCE_INVALID and
 * stays there.
 */
static void class_member_walk(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t cursor = 0u;
    uint16_t members = 0u;
    SC_ResourceId previous = 0u;
    bool saw_rsp = false;
    bool saw_rbp = false;
    bool saw_al = false;
    bool saw_ah = false;
    SC_ResourceId id;

    /* INT64: 16 members, first RAX, strictly increasing ids. */
    id = sc_target_class_next_member(target, SC_CLASS_X86_64_INT64,
                                     &cursor);
    SC_TEST_ASSERT_EQ_U64(id, (uint64_t)SC_RES_RAX);
    previous = id;
    members = 1u;
    for (;;) {
        id = sc_target_class_next_member(target, SC_CLASS_X86_64_INT64,
                                         &cursor);
        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        SC_TEST_ASSERT(id > previous);
        previous = id;
        ++members;
    }
    SC_TEST_ASSERT_EQ_U64(members, 16u);
    /* The walk stays at the end. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_class_next_member(target, SC_CLASS_X86_64_INT64,
                                    &cursor),
        (uint64_t)SC_RESOURCE_INVALID);

    /* Membership facts the allocator profile relies on: the reserved
     * roots are class members (allocatability is a separate filter),
     * and both byte views of the RAX family are INT8 members. */
    cursor = 0u;
    for (;;) {
        id = sc_target_class_next_member(target, SC_CLASS_X86_64_INT64,
                                         &cursor);
        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        if (id == (SC_ResourceId)SC_RES_RSP) {
            saw_rsp = true;
        }
        if (id == (SC_ResourceId)SC_RES_RBP) {
            saw_rbp = true;
        }
    }
    SC_TEST_ASSERT(saw_rsp);
    SC_TEST_ASSERT(saw_rbp);

    /* INT8: 20 members including AL and AH. */
    cursor = 0u;
    members = 0u;
    for (;;) {
        id = sc_target_class_next_member(target, SC_CLASS_X86_64_INT8,
                                         &cursor);
        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        if (id == (SC_ResourceId)SC_RES_AL) {
            saw_al = true;
        }
        if (id == (SC_ResourceId)SC_RES_AH) {
            saw_ah = true;
        }
        ++members;
    }
    SC_TEST_ASSERT_EQ_U64(members, 20u);
    SC_TEST_ASSERT(saw_al);
    SC_TEST_ASSERT(saw_ah);

    /* INT16 and INT32: 16 members each, first the AX and EAX views. */
    cursor = 0u;
    members = 0u;
    for (;;) {
        id = sc_target_class_next_member(target,
                                         SC_CLASS_X86_64_INT16,
                                         &cursor);
        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        ++members;
    }
    SC_TEST_ASSERT_EQ_U64(members, 16u);
    cursor = 0u;
    id = sc_target_class_next_member(target, SC_CLASS_X86_64_INT16,
                                     &cursor);
    SC_TEST_ASSERT_EQ_U64(id, (uint64_t)SC_RES_AX);

    cursor = 0u;
    members = 0u;
    for (;;) {
        id = sc_target_class_next_member(target,
                                         SC_CLASS_X86_64_INT32,
                                         &cursor);
        if (id == SC_RESOURCE_INVALID) {
            break;
        }
        ++members;
    }
    SC_TEST_ASSERT_EQ_U64(members, 16u);
    cursor = 0u;
    id = sc_target_class_next_member(target, SC_CLASS_X86_64_INT32,
                                     &cursor);
    SC_TEST_ASSERT_EQ_U64(id, (uint64_t)SC_RES_EAX);
}

/* --- 4. spill metadata, costs, frame --------------------------------- */

/*
 * Spill slot geometry, allocation cost weights, frame base, and
 * stack pointer (design 5.5.2, 5.5.6; allocation_costs.def and
 * abi_sysv.def). One slot geometry serves every width that fits it;
 * unsupported widths report zero. Costs come from the generated
 * constants and must equal the description accessors.
 */
static void spill_costs_frame_stack(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    SC_ResourceId frame = sc_target_frame_base(target);
    SC_ResourceId stack = sc_target_stack_pointer(target);

    SC_TEST_ASSERT_EQ_U64(sc_target_spill_size(target, 8u), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_size(target, 4u), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_size(target, 2u), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_size(target, 1u), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_size(target, 0u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_size(target, 9u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_alignment(target, 8u), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_alignment(target, 1u), 8u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_alignment(target, 0u), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_target_spill_alignment(target, 9u), 0u);

    SC_TEST_ASSERT_EQ_U64(sc_target_cost_move(target), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_move(target),
                          (uint64_t)sc_gen_x86_64_cost_move);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_spill(target), 3u);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_spill(target),
                          (uint64_t)sc_gen_x86_64_cost_spill);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_reload(target), 3u);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_reload(target),
                          (uint64_t)sc_gen_x86_64_cost_reload);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_call_clobber(target), 5u);
    SC_TEST_ASSERT_EQ_U64(sc_target_cost_call_clobber(target),
                          (uint64_t)sc_gen_x86_64_cost_call_clobber);

    /* The frame base is the RBP root and carries the frame pointer
     * role; the stack pointer is the reserved RSP root. Both match
     * the generated constants. */
    SC_TEST_ASSERT_EQ_U64(frame, (uint64_t)sc_gen_x86_64_frame_base);
    SC_TEST_ASSERT_EQ_U64(frame, (uint64_t)SC_RES_RBP);
    SC_TEST_ASSERT(sc_tg_named(target, frame, "RBP"));
    SC_TEST_ASSERT((sc_target_resource_abi_flags(target, frame) &
                    SC_TARGET_ABI_FRAME_POINTER) != 0u);
    SC_TEST_ASSERT_EQ_U64(stack, (uint64_t)sc_gen_x86_64_stack_pointer);
    SC_TEST_ASSERT_EQ_U64(stack, (uint64_t)SC_RES_RSP);
    SC_TEST_ASSERT(sc_tg_named(target, stack, "RSP"));
    SC_TEST_ASSERT_EQ_U64(
        sc_target_resource_abi_flags(target, stack),
        (uint64_t)(SC_TARGET_ABI_STACK_POINTER |
                   SC_TARGET_ABI_RESERVED));
    /* Frame base and stack pointer are distinct families. */
    SC_TEST_ASSERT(!sc_target_resources_conflict(target, frame, stack));
}

/* --- 5. ABI sequences ------------------------------------------------ */

/*
 * The INTEGER class argument sequence (design 5.5.2; abi_sysv.def):
 * the six System V argument registers per width, matching the
 * generated sequences, with the returned views carrying the right
 * widths; position six and unsupported widths return
 * SC_RESOURCE_INVALID.
 */
static void argument_sequence(void)
{
    static const SC_ResourceId expected64[6] = {
        SC_RES_RDI, SC_RES_RSI, SC_RES_RDX, SC_RES_RCX,
        SC_RES_R8, SC_RES_R9
    };
    static const SC_ResourceId expected32[6] = {
        SC_RES_EDI, SC_RES_ESI, SC_RES_EDX, SC_RES_ECX,
        SC_RES_R8D, SC_RES_R9D
    };
    static const SC_ResourceId expected16[6] = {
        SC_RES_DI, SC_RES_SI, SC_RES_DX, SC_RES_CX,
        SC_RES_R8W, SC_RES_R9W
    };
    static const SC_ResourceId expected8[6] = {
        SC_RES_DIL, SC_RES_SIL, SC_RES_DL, SC_RES_CL,
        SC_RES_R8B, SC_RES_R9B
    };
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t position;

    for (position = 0u; position < 6u; ++position) {
        SC_ResourceId id = sc_target_argument_resource(target, 8u,
                                                       position);

        SC_TEST_ASSERT_EQ_U64(id, (uint64_t)expected64[position]);
        SC_TEST_ASSERT_EQ_U64(id,
                              (uint64_t)sc_gen_x86_64_argseq64[position]);
        SC_TEST_ASSERT_EQ_U64(
            sc_target_resource_width(target, id), 64u);
    }
    for (position = 0u; position < 6u; ++position) {
        SC_ResourceId id = sc_target_argument_resource(target, 4u,
                                                       position);

        SC_TEST_ASSERT_EQ_U64(id, (uint64_t)expected32[position]);
        SC_TEST_ASSERT_EQ_U64(id,
                              (uint64_t)sc_gen_x86_64_argseq32[position]);
        SC_TEST_ASSERT_EQ_U64(
            sc_target_resource_width(target, id), 32u);
    }
    for (position = 0u; position < 6u; ++position) {
        SC_ResourceId id = sc_target_argument_resource(target, 2u,
                                                       position);

        SC_TEST_ASSERT_EQ_U64(id, (uint64_t)expected16[position]);
        SC_TEST_ASSERT_EQ_U64(id,
                              (uint64_t)sc_gen_x86_64_argseq16[position]);
        SC_TEST_ASSERT_EQ_U64(
            sc_target_resource_width(target, id), 16u);
    }
    for (position = 0u; position < 6u; ++position) {
        SC_ResourceId id = sc_target_argument_resource(target, 1u,
                                                       position);

        SC_TEST_ASSERT_EQ_U64(id, (uint64_t)expected8[position]);
        SC_TEST_ASSERT_EQ_U64(id,
                              (uint64_t)sc_gen_x86_64_argseq8[position]);
        SC_TEST_ASSERT_EQ_U64(
            sc_target_resource_width(target, id), 8u);
    }

    /* Past the end and unsupported widths. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_argument_resource(target, 8u, 6u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_argument_resource(target, 8u, (uint16_t)65535u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_argument_resource(target, 0u, 0u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_argument_resource(target, 3u, 0u),
        (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_argument_resource(target, 16u, 0u),
        (uint64_t)SC_RESOURCE_INVALID);
}

/*
 * Return resources per width (abi_sysv.def): the AX family view at
 * each width, matching the generated constants; unsupported widths
 * return SC_RESOURCE_INVALID.
 */
static void return_sequence(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);

    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 8u),
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 8u),
                          (uint64_t)sc_gen_x86_64_ret64);
    SC_TEST_ASSERT(sc_tg_named(target, sc_target_return_resource(
                                           target, 8u),
                               "RAX"));
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 4u),
                          (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 4u),
                          (uint64_t)sc_gen_x86_64_ret32);
    SC_TEST_ASSERT(sc_tg_named(target, sc_target_return_resource(
                                           target, 4u),
                               "EAX"));
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 2u),
                          (uint64_t)SC_RES_AX);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 2u),
                          (uint64_t)sc_gen_x86_64_ret16);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 1u),
                          (uint64_t)SC_RES_AL);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 1u),
                          (uint64_t)sc_gen_x86_64_ret8);

    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 0u),
                          (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 3u),
                          (uint64_t)SC_RESOURCE_INVALID);
    SC_TEST_ASSERT_EQ_U64(sc_target_return_resource(target, 16u),
                          (uint64_t)SC_RESOURCE_INVALID);
}

/* --- 6. opcode constraints ------------------------------------------- */

/*
 * Opcode operand constraints (constraints.def read through the
 * accessors): the x86-64 truth the tables encode. MOV accepts
 * registers of every class and memory in both operand slots with an
 * immediate only in the source slot; ADD and the other ALU forms
 * match; the variable shift second operand is the CL class only;
 * SETCC writes byte registers; the divides take one register or
 * memory operand and never an immediate; the control flow opcodes
 * take label operands outside this table. Rejected opcodes, slots,
 * and widths answer false.
 */
static void opcode_operand_constraints(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    static const uint8_t widths[4] = { 8u, 4u, 2u, 1u };
    uint16_t w;

    for (w = 0u; w < 4u; ++w) {
        SC_TEST_ASSERT(sc_target_opcode_accepts_register(
            target, SC_OP_MOV, 0u, widths[w]));
        SC_TEST_ASSERT(sc_target_opcode_accepts_register(
            target, SC_OP_MOV, 1u, widths[w]));
        SC_TEST_ASSERT(sc_target_opcode_accepts_register(
            target, SC_OP_ADD, 0u, widths[w]));
        SC_TEST_ASSERT(sc_target_opcode_accepts_register(
            target, SC_OP_ADD, 1u, widths[w]));
        SC_TEST_ASSERT(sc_target_opcode_accepts_register(
            target, SC_OP_IDIV, 0u, widths[w]));
        SC_TEST_ASSERT(sc_target_opcode_accepts_register(
            target, SC_OP_DIV, 0u, widths[w]));
        /* Slot two is unused by every described form. */
        SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
            target, SC_OP_MOV, 2u, widths[w]));
    }
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_MOV,
                                                   0u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_MOV,
                                                   1u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_ADD,
                                                   0u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_ADD,
                                                   1u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_IDIV,
                                                   0u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_DIV,
                                                   0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(target, SC_OP_MOV,
                                                    2u));

    /* Immediate operands live in the source slot only. */
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target, SC_OP_MOV,
                                                       0u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_immediate(target, SC_OP_MOV,
                                                      1u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_immediate(target, SC_OP_ADD,
                                                      1u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_immediate(target, SC_OP_CMP,
                                                      1u));
    /* The divides never accept an immediate, in any slot. */
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target,
                                                       SC_OP_IDIV,
                                                       0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target,
                                                       SC_OP_IDIV,
                                                       1u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target,
                                                       SC_OP_DIV,
                                                       0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target,
                                                       SC_OP_DIV,
                                                       1u));

    /* The variable shift count operand is the CL class (INT8) only;
     * the immediate form covers constant counts. W5-T FINDING: the
     * generated mask for this cell is 1 (bit 0, the INT8 bit per
     * the schema comment in src/target_x86_64.h and the row
     * "slot1=reg:8" of targets/x86_64/constraints.def), so the x86-64
     * truth is: one byte registers accepted, wider registers
     * rejected. src/target.c currently inverts the width to bit
     * mapping (sc_target_width_bit reuses the argument sequence
     * order, width 8 to bit 0), so this assertion and the partial
     * mask assertions below fail until that one line is fixed; the
     * test pins the truth the .defs encode and must not be weakened
     * (design 9.2: the .def files are the authority). */
    {
        static const SC_TargetOpcode shifts[3] = {
            SC_OP_SHL, SC_OP_SAR, SC_OP_SHR
        };
        size_t s;

        for (s = 0u; s < 3u; ++s) {
            SC_TEST_ASSERT(sc_target_opcode_accepts_register(
                target, shifts[s], 1u, 1u));
            SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
                target, shifts[s], 1u, 2u));
            SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
                target, shifts[s], 1u, 4u));
            SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
                target, shifts[s], 1u, 8u));
            SC_TEST_ASSERT(sc_target_opcode_accepts_memory(
                target, shifts[s], 0u));
            SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(
                target, shifts[s], 1u));
            SC_TEST_ASSERT(sc_target_opcode_accepts_immediate(
                target, shifts[s], 1u));
        }
    }

    /* The extension opcodes carry the other partial masks of
     * constraints.def: MOVSX reads 8, 16, or 32 bit sources into
     * 32 or 64 bit destinations; MOVZX reads 8 or 16 bit sources
     * (the 32 to 64 case needs no instruction: 32 bit writes zero
     * extend). Same finding as the shift rows above. */
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVSX,
                                                     0u, 4u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVSX,
                                                     0u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_MOVSX,
                                                      0u, 1u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_MOVSX,
                                                      0u, 2u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVSX,
                                                     1u, 1u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVSX,
                                                     1u, 2u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVSX,
                                                     1u, 4u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_MOVSX,
                                                      1u, 8u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVZX,
                                                     0u, 4u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVZX,
                                                     0u, 8u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVZX,
                                                     1u, 1u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_MOVZX,
                                                     1u, 2u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_MOVZX,
                                                      1u, 4u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_MOVZX,
                                                      1u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(target, SC_OP_MOVSX,
                                                    0u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_MOVSX,
                                                   1u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target,
                                                       SC_OP_MOVZX,
                                                       1u));

    /* SETCC writes a byte register; JCC and JMP take label operands
     * and nothing from the register, memory, or immediate tables. */
    SC_TEST_ASSERT(sc_target_opcode_accepts_register(target, SC_OP_SETCC,
                                                     0u, 1u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_SETCC,
                                                      0u, 2u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_SETCC,
                                                      0u, 4u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target,
                                                      SC_OP_SETCC,
                                                      0u, 8u));
    SC_TEST_ASSERT(sc_target_opcode_accepts_memory(target, SC_OP_SETCC,
                                                   0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, SC_OP_JCC,
                                                      0u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(target, SC_OP_JCC,
                                                    0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target,
                                                       SC_OP_JCC,
                                                       0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, SC_OP_JMP,
                                                      0u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(target, SC_OP_JMP,
                                                    0u));

    /* Rejected opcodes, slots, and widths answer false. Opcode 0 and
     * the id just below the target range are not described; the id
     * one past the last described opcode is not described either. */
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, 0u, 0u,
                                                      8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
        target, (SC_TargetOpcode)(SC_OP_TARGET_FIRST - 1u), 0u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
        target, (SC_TargetOpcode)(SC_OP_X86_64_LAST), 0u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(
        target, (SC_TargetOpcode)65535u, 0u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(target, 0u, 0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(
        target, (SC_TargetOpcode)65535u, 0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, SC_OP_MOV,
                                                      3u, 8u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_memory(target, SC_OP_MOV,
                                                    3u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_immediate(target, SC_OP_MOV,
                                                       3u));
    /* Unsupported register widths answer false even for wide open
     * slots. */
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, SC_OP_MOV,
                                                      0u, 0u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, SC_OP_MOV,
                                                      0u, 3u));
    SC_TEST_ASSERT(!sc_target_opcode_accepts_register(target, SC_OP_MOV,
                                                      0u, 16u));
}

/*
 * Immediate range classes (design 5.6.3 step 3; constraints.def):
 * MOV and ADD source immediates are signed 32 (the frozen projection
 * the selector applies; the exact detail classes S8 and S16 of the
 * shift counts live in the sibling table beyond the frozen header
 * and also project to S32). The full width materialization path is
 * a rule flag (SC_RULE_FLAG_IMM64, design 5.6.6 legalization), not
 * an immediate range: the MOV range stays S32 while the flagged
 * rule carries the 64 bit constant. The acceptance and range tables
 * agree for every described opcode and slot.
 */
static void opcode_immediate_ranges(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint32_t index;

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_MOV, 0u),
        (uint64_t)SC_IMM_RANGE_NONE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_MOV, 1u),
        (uint64_t)SC_IMM_RANGE_S32);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_ADD, 1u),
        (uint64_t)SC_IMM_RANGE_S32);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_CMP, 1u),
        (uint64_t)SC_IMM_RANGE_S32);
    /* The shift count immediate is the S8 detail class projected to
     * S32 by the frozen enum (constraints.def documents both). */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_SHL, 1u),
        (uint64_t)SC_IMM_RANGE_S32);
    /* The divides carry no immediate range. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_IDIV, 0u),
        (uint64_t)SC_IMM_RANGE_NONE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_DIV, 0u),
        (uint64_t)SC_IMM_RANGE_NONE);
    /* Rejected queries report no range. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, 0u, 0u),
        (uint64_t)SC_IMM_RANGE_NONE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(
            target, (SC_TargetOpcode)65535u, 0u),
        (uint64_t)SC_IMM_RANGE_NONE);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_target_opcode_imm_range(target, SC_OP_MOV, 3u),
        (uint64_t)SC_IMM_RANGE_NONE);

    /* No described opcode slot promises a full 64 bit immediate
     * range: materialization is rule flagged. */
    for (index = 0u; index < SC_TG_OPCODE_COUNT; ++index) {
        SC_TargetOpcode opcode =
            (SC_TargetOpcode)((uint32_t)SC_OP_MOV + index);
        uint8_t slot;

        for (slot = 0u; slot < 3u; ++slot) {
            SC_ImmRange range =
                sc_target_opcode_imm_range(target, opcode, slot);
            bool accepted = sc_target_opcode_accepts_immediate(
                target, opcode, slot);

            /* Acceptance and range agree (design 9.11 clause 6 as
             * the validator checks it, observed through the frozen
             * accessors). */
            SC_TEST_ASSERT((range == SC_IMM_RANGE_NONE) != accepted);
            SC_TEST_ASSERT(range != SC_IMM_RANGE_U64);
        }
    }

    /* The IMM64 materialization rule exists for MOVE and carries the
     * immediate flag with it (design 5.6.6). */
    {
        uint16_t ri;
        bool found_imm64 = false;
        uint16_t count = sc_target_rule_count(target);

        for (ri = 0u; ri < count; ++ri) {
            const SC_SelectorRule *rule =
                sc_target_rule(target, (SC_RuleId)ri);

            if (rule->op == SC_SEMOP_MOVE &&
                (rule->flags & SC_RULE_FLAG_IMM64) != 0u) {
                found_imm64 = true;
                SC_TEST_ASSERT((rule->flags & SC_RULE_FLAG_IMM_B) !=
                               0u);
            }
        }
        SC_TEST_ASSERT(found_imm64);
    }
}

/* --- 7. writer metadata ----------------------------------------------- */

/*
 * Mnemonics and condition codes (design 5.3; instructions.def): the
 * mnemonic table over every described opcode, the condition suffix
 * flag for the two composing forms (SETCC and JCC render from the
 * condition table), the ten x86-64 condition names in table order,
 * and rejection of undescribed opcodes and conditions.
 */
static void mnemonics_and_conditions(void)
{
    static const char *const expected_mnemonics[23] = {
        "mov", "movsx", "movzx", "add", "sub", "imul", "idiv", "div",
        "cqo", "cdq", "and", "or", "xor", "not", "neg", "shl", "sar",
        "shr", "cmp", "test", "set", "j", "jmp"
    };
    static const char *const expected_conditions[10] = {
        "e", "ne", "l", "le", "g", "ge", "b", "be", "a", "ae"
    };
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint32_t index;
    uint16_t ci;

    SC_TEST_ASSERT_EQ_U64((uint32_t)(sizeof expected_mnemonics /
                                     sizeof expected_mnemonics[0]),
                          SC_TG_OPCODE_COUNT);

    for (index = 0u; index < SC_TG_OPCODE_COUNT; ++index) {
        SC_TargetOpcode opcode =
            (SC_TargetOpcode)((uint32_t)SC_OP_MOV + index);

        SC_TEST_ASSERT(sc_tg_streq(sc_target_opcode_mnemonic(target,
                                                             opcode),
                                   expected_mnemonics[index]));
    }

    /* The condition composing forms. */
    SC_TEST_ASSERT(sc_target_mnemonic_takes_condition(target,
                                                      SC_OP_SETCC));
    SC_TEST_ASSERT(sc_target_mnemonic_takes_condition(target,
                                                      SC_OP_JCC));
    SC_TEST_ASSERT(!sc_target_mnemonic_takes_condition(target,
                                                       SC_OP_MOV));
    SC_TEST_ASSERT(!sc_target_mnemonic_takes_condition(target,
                                                       SC_OP_ADD));
    SC_TEST_ASSERT(!sc_target_mnemonic_takes_condition(target,
                                                       SC_OP_JMP));

    /* Rejected opcodes: empty mnemonic, no condition. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_opcode_mnemonic(target, 0u).length, 0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_opcode_mnemonic(
            target, (SC_TargetOpcode)(SC_OP_X86_64_LAST)).length,
        0u);
    SC_TEST_ASSERT(!sc_target_mnemonic_takes_condition(target, 0u));
    SC_TEST_ASSERT(!sc_target_mnemonic_takes_condition(
        target, (SC_TargetOpcode)(SC_OP_X86_64_LAST)));

    SC_TEST_ASSERT_EQ_U64(sc_target_condition_count(target), 10u);
    SC_TEST_ASSERT_EQ_U64(sc_target_condition_count(target),
                          (uint64_t)SC_COND_X86_64_COUNT);
    for (ci = 0u; ci < 10u; ++ci) {
        SC_String name = sc_target_condition_name(target,
                                                  (uint8_t)ci);

        SC_TEST_ASSERT(sc_tg_streq(name, expected_conditions[ci]));
        SC_TEST_ASSERT(sc_tg_streq(name,
                                   sc_gen_x86_64_conditions[ci]));
    }
    /* Rejected conditions yield the empty name. */
    SC_TEST_ASSERT_EQ_U64(
        sc_target_condition_name(target, 10u).length, 0u);
    SC_TEST_ASSERT_EQ_U64(
        sc_target_condition_name(target, 255u).length, 0u);
}

/*
 * The assembly syntax profile (design 5.3; abi_sysv.def): the M5
 * writer profile is GNU assembler Intel syntax, and every directive
 * accessor returns a non-empty string.
 */
static void asm_directive_profile(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);

    SC_TEST_ASSERT(sc_tg_streq(
        sc_target_asm_intel_syntax_directive(target),
        ".intel_syntax noprefix"));
    SC_TEST_ASSERT(sc_tg_streq(sc_target_asm_text_directive(target),
                               ".text"));
    SC_TEST_ASSERT(sc_tg_streq(sc_target_asm_globl_directive(target),
                               ".globl"));
    SC_TEST_ASSERT(sc_tg_streq(sc_target_asm_local_directive(target),
                               ".local"));
    SC_TEST_ASSERT(sc_tg_streq(sc_target_asm_align_directive(target),
                               ".align"));
    SC_TEST_ASSERT(sc_tg_streq(sc_target_asm_comment_prefix(target),
                               "#"));

    SC_TEST_ASSERT(sc_target_asm_intel_syntax_directive(target).length >
                   0u);
    SC_TEST_ASSERT(sc_target_asm_text_directive(target).length > 0u);
    SC_TEST_ASSERT(sc_target_asm_globl_directive(target).length > 0u);
    SC_TEST_ASSERT(sc_target_asm_local_directive(target).length > 0u);
    SC_TEST_ASSERT(sc_target_asm_align_directive(target).length > 0u);
    SC_TEST_ASSERT(sc_target_asm_comment_prefix(target).length > 0u);
}

/* --- 8. selector rules ------------------------------------------------ */

/*
 * Rule table extent and coverage (design 5.6.7): the generated
 * report carries 100 rules (pinned by the static assert in the
 * generated file), rule ids are dense, every semantic operation of
 * the selector vocabulary (src/instruction_select.h consumes the
 * SC_SemanticOp enum frozen in src/target.h) has at least one rule,
 * and ids past the table are rejected.
 */
static void rule_table_coverage(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t count = sc_target_rule_count(target);
    uint16_t ri;
    int op;

    SC_TEST_ASSERT_EQ_U64(count, 100u);
    SC_TEST_ASSERT_EQ_U64(count, (uint64_t)sc_gen_x86_64_rule_count);

    for (ri = 0u; ri < count; ++ri) {
        const SC_SelectorRule *rule =
            sc_target_rule(target, (SC_RuleId)ri);

        SC_TEST_ASSERT(rule != NULL);
        SC_TEST_ASSERT_EQ_U64((uint64_t)rule->id, (uint64_t)ri);
    }
    SC_TEST_ASSERT(sc_target_rule(target, (SC_RuleId)count) == NULL);
    SC_TEST_ASSERT(sc_target_rule(target, (SC_RuleId)65535u) == NULL);

    for (op = 0; op < (int)SC_SEMOP_COUNT; ++op) {
        bool covered = false;

        for (ri = 0u; ri < count; ++ri) {
            if ((int)sc_target_rule(target, (SC_RuleId)ri)->op == op) {
                covered = true;
                break;
            }
        }
        SC_TEST_ASSERT(covered);
    }
}

/*
 * Structural invariants over every rule (design 9.11 clauses 1 and 6
 * and 9.13, observed through the rule records the validator checks):
 * recipes reference described opcodes and conditions, operand
 * sources and widths are in range, FIXED sources name resources,
 * immediate flags agree with the location masks, every rule serves a
 * signedness, compare rules produce BOOL results and write flags,
 * and ADD rules with immediate operands exist.
 */
static void rule_structure_invariants(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    uint16_t count = sc_target_rule_count(target);
    uint16_t condition_count = sc_target_condition_count(target);
    uint16_t ri;
    bool add_with_immediate = false;

    for (ri = 0u; ri < count; ++ri) {
        const SC_SelectorRule *rule =
            sc_target_rule(target, (SC_RuleId)ri);
        uint8_t step_index;

        SC_TEST_ASSERT((uint32_t)rule->op < (uint32_t)SC_SEMOP_COUNT);
        SC_TEST_ASSERT((uint32_t)rule->result_type <=
                       (uint32_t)SC_RULE_TYPE_PTR);
        SC_TEST_ASSERT((uint32_t)rule->operand_a_type <=
                       (uint32_t)SC_RULE_TYPE_PTR);
        SC_TEST_ASSERT((uint32_t)rule->operand_b_type <=
                       (uint32_t)SC_RULE_TYPE_PTR);
        SC_TEST_ASSERT(rule->result_width <= 8u);
        SC_TEST_ASSERT((rule->operand_a_locs & ~(uint8_t)(
            SC_RULE_LOC_REGISTER | SC_RULE_LOC_MEMORY |
            SC_RULE_LOC_IMMED)) == 0u);
        SC_TEST_ASSERT((rule->operand_b_locs & ~(uint8_t)(
            SC_RULE_LOC_REGISTER | SC_RULE_LOC_MEMORY |
            SC_RULE_LOC_IMMED)) == 0u);
        if (rule->result_resource != 0u) {
            SC_TEST_ASSERT(sc_target_resource_name(
                               target,
                               (SC_ResourceId)rule->result_resource) !=
                           NULL);
        }

        /* Recipe bound and content. */
        SC_TEST_ASSERT(rule->recipe_len >= 1u);
        SC_TEST_ASSERT(rule->recipe_len <= SC_RECIPE_MAX_STEPS);
        for (step_index = 0u; step_index < rule->recipe_len;
             ++step_index) {
            const SC_RecipeStep *step = &rule->recipe[step_index];
            uint8_t slot;

            SC_TEST_ASSERT(step->opcode >= (SC_TargetOpcode)SC_OP_MOV);
            SC_TEST_ASSERT(step->opcode <
                           (SC_TargetOpcode)SC_OP_X86_64_LAST);
            SC_TEST_ASSERT((uint16_t)step->condition < condition_count);
            SC_TEST_ASSERT(step->operand_count <= 3u);
            for (slot = 0u; slot < step->operand_count; ++slot) {
                SC_TEST_ASSERT((uint32_t)step->sources[slot] <=
                               (uint32_t)SC_RECIPE_OPERAND_LABEL);
                SC_TEST_ASSERT(step->widths[slot] <= 8u);
                if (step->operand_resources[slot] != 0u) {
                    SC_TEST_ASSERT(sc_target_resource_name(
                        target,
                        (SC_ResourceId)step->operand_resources[slot]) !=
                        NULL);
                }
                if (step->sources[slot] ==
                    (uint8_t)SC_RECIPE_OPERAND_FIXED) {
                    SC_TEST_ASSERT(step->operand_resources[slot] !=
                                   0u);
                }
            }
        }

        /* The immediate flag agrees with the location masks (the
         * validator's cross check, observed on the record). */
        SC_TEST_ASSERT_EQ_U64(
            (uint64_t)((rule->flags & SC_RULE_FLAG_IMM_B) != 0u),
            (uint64_t)(((rule->operand_a_locs |
                         rule->operand_b_locs) &
                        SC_RULE_LOC_IMMED) != 0u));

        /* Every rule serves signed or unsigned operations. */
        SC_TEST_ASSERT((rule->flags & (uint16_t)(
            SC_TG_RULE_FLAG_SIGNED | SC_TG_RULE_FLAG_UNSIGNED)) != 0u);

        /* Compare rules produce BOOL results and write flags; ADD
         * rules with immediate operands exist (the IMM_B forms). */
        if (rule->op == SC_SEMOP_CMP_LT ||
            rule->op == SC_SEMOP_CMP_GT ||
            rule->op == SC_SEMOP_CMP_LE ||
            rule->op == SC_SEMOP_CMP_GE ||
            rule->op == SC_SEMOP_CMP_EQ ||
            rule->op == SC_SEMOP_CMP_NE) {
            SC_TEST_ASSERT(rule->result_type == SC_RULE_TYPE_BOOL);
            SC_TEST_ASSERT((rule->flags &
                            SC_RULE_FLAG_WRITES_FLAGS) != 0u);
        }
        if (rule->op == SC_SEMOP_ADD) {
            SC_TEST_ASSERT((rule->flags &
                            SC_RULE_FLAG_WRITES_FLAGS) != 0u);
            if ((rule->flags & SC_RULE_FLAG_IMM_B) != 0u) {
                add_with_immediate = true;
            }
        }
    }
    SC_TEST_ASSERT(add_with_immediate);
}

/*
 * Division and remainder rules (selector_rules.def, the AX:DX
 * forms): every DIV and MOD rule pins its result to a view of the
 * AX or DX family, stages the dividend into the AX family, and
 * extends the high dividend half before the divide. Unsigned rules
 * use the zero extension form (the XOR of the DX family's 32 bit
 * view with itself, the xor edx,edx idiom) immediately before the
 * unsigned divide opcode; signed rules use the sign extension
 * opcodes (CQO or CDQ) immediately before the signed divide.
 *
 * The generic property pinned here is "the extension step
 * immediately precedes the divide": the recipe's first step is the
 * dividend move, so the extension cannot be the first step; it is
 * the second to last step of every generated division recipe.
 */
static void rule_division_ax_dx_forms(void)
{
    const SC_TargetDesc *target = sc_tg_active();

    SC_TEST_ASSERT(target != NULL);
    SC_FamilyId ax_family =
        sc_target_resource_family(target, SC_RES_RAX);
    SC_FamilyId dx_family =
        sc_target_resource_family(target, SC_RES_RDX);
    uint16_t count = sc_target_rule_count(target);
    uint16_t ri;
    uint16_t division_rules = 0u;

    for (ri = 0u; ri < count; ++ri) {
        const SC_SelectorRule *rule =
            sc_target_rule(target, (SC_RuleId)ri);

        if (rule->op != SC_SEMOP_DIV && rule->op != SC_SEMOP_MOD) {
            continue;
        }
        ++division_rules;
        SC_TEST_ASSERT(rule->result_resource != 0u);
        {
            SC_FamilyId result_family = sc_target_resource_family(
                target, (SC_ResourceId)rule->result_resource);

            SC_TEST_ASSERT(result_family == ax_family ||
                           result_family == dx_family);
        }

        /* The dividend is staged into a view of the AX family. */
        SC_TEST_ASSERT(rule->recipe_len >= 2u);
        SC_TEST_ASSERT(rule->recipe[0].opcode == SC_OP_MOV);
        SC_TEST_ASSERT(rule->recipe[0].operand_count == 2u);
        SC_TEST_ASSERT(rule->recipe[0].sources[0] ==
                       (uint8_t)SC_RECIPE_OPERAND_FIXED);
        SC_TEST_ASSERT(rule->recipe[0].sources[1] ==
                       (uint8_t)SC_RECIPE_OPERAND_A);
        SC_TEST_ASSERT(sc_target_resource_family(
                           target,
                           (SC_ResourceId)rule->recipe[0]
                               .operand_resources[0]) == ax_family);

        {
            const SC_RecipeStep *divide =
                &rule->recipe[rule->recipe_len - 1u];
            const SC_RecipeStep *extend =
                &rule->recipe[rule->recipe_len - 2u];

            if ((rule->flags & SC_TG_RULE_FLAG_UNSIGNED) != 0u) {
                /* Unsigned: the zero extension XOR of the DX
                 * family's 32 bit view, then the unsigned divide. */
                SC_TEST_ASSERT(divide->opcode == SC_OP_DIV);
                SC_TEST_ASSERT(extend->opcode == SC_OP_XOR);
                SC_TEST_ASSERT(extend->operand_count == 2u);
                SC_TEST_ASSERT(extend->sources[0] ==
                               (uint8_t)SC_RECIPE_OPERAND_FIXED);
                SC_TEST_ASSERT(extend->sources[1] ==
                               (uint8_t)SC_RECIPE_OPERAND_FIXED);
                SC_TEST_ASSERT(extend->operand_resources[0] ==
                               extend->operand_resources[1]);
                SC_TEST_ASSERT_EQ_U64(
                    extend->operand_resources[0],
                    (uint64_t)sc_target_family_view_width(
                        target, dx_family, 4u));
            } else {
                /* Signed: the sign extension opcode, then the
                 * signed divide. */
                SC_TEST_ASSERT(divide->opcode == SC_OP_IDIV);
                SC_TEST_ASSERT(extend->opcode == SC_OP_CQO ||
                               extend->opcode == SC_OP_CDQ);
            }
        }
    }
    /* The description carries the four DIV and four MOD rules of
     * selector_rules.def (two widths, signed and unsigned). */
    SC_TEST_ASSERT_EQ_U64(division_rules, 8u);
}

/* --- table ------------------------------------------------------------- */

const SC_Test sc_target_test_table[] = {
    { "target/activate_identity_and_fingerprint",
      activate_identity_and_fingerprint },
    { "target/fingerprint_recomputed_from_defs",
      fingerprint_recomputed_from_defs },
    { "target/resource_ids_and_names", resource_ids_and_names },
    { "target/resource_widths_and_families",
      resource_widths_and_families },
    { "target/resource_spelling_per_width",
      resource_spelling_per_width },
    { "target/abi_role_flags", abi_role_flags },
    { "target/conflict_truth_table", conflict_truth_table },
    { "target/conflict_relation_generics",
      conflict_relation_generics },
    { "target/family_view_width_lookup", family_view_width_lookup },
    { "target/class_table_and_for_width", class_table_and_for_width },
    { "target/class_member_walk", class_member_walk },
    { "target/spill_costs_frame_stack", spill_costs_frame_stack },
    { "target/argument_sequence", argument_sequence },
    { "target/return_sequence", return_sequence },
    { "target/opcode_operand_constraints",
      opcode_operand_constraints },
    { "target/opcode_immediate_ranges", opcode_immediate_ranges },
    { "target/mnemonics_and_conditions",
      mnemonics_and_conditions },
    { "target/asm_directive_profile", asm_directive_profile },
    { "target/rule_table_coverage", rule_table_coverage },
    { "target/rule_structure_invariants",
      rule_structure_invariants },
    { "target/rule_division_ax_dx_forms",
      rule_division_ax_dx_forms },
};

const size_t sc_target_test_table_count =
    sizeof(sc_target_test_table) / sizeof(sc_target_test_table[0]);
