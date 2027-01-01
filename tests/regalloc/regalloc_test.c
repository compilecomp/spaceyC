/*
 * Register allocator tests (design sections 5.5, 9.12; the test
 * battery of the W5-E brief).
 *
 * These tests link with the target description module (src/target.c
 * plus the generated src/target_x86_64.c) and the instruction spool
 * (src/instruction.c). Target facts asserted here (resource ids,
 * class member order, the count of allocatable width 8 registers)
 * come from src/target_x86_64.h and the identity contract pinned
 * there; tests may name target constants, the allocator module may
 * not. The test binary runs from the repository root (the make
 * harness does): the spool is created with the temp directory
 * "build", created by the fixture when missing, matching the
 * pattern the spool module's own tests use.
 *
 * Live value descriptors are constructed with both location and the
 * keyed union member set (the frozen instruction.h documents both:
 * the kind comments name location, the union comment keys u by
 * kind), so the tests stay valid under either reading.
 *
 * The reload counter stays zero in every test below: the M5 request
 * path never builds a reload move (the selector materializes
 * spilled operands through its own MOVE rules), and the allocator
 * counts reloads only for callback moves whose source descriptor is
 * a spill slot (the documented M5.3 evidence path).
 *
 * No GCC probes were needed for this module: no C23 semantic corner
 * arises in register allocation.
 */

#include "instruction.h"
#include "regalloc.h"
#include "target.h"
#include "target_x86_64.h"
#include "scstd/arena.h"
#include "test_harness.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>

/* --- fixture ----------------------------------------------------------- */

typedef struct {
    SC_Arena arena;             /* scratch borrowed by spool and allocator */
    SC_Spool *spool;            /* owns the spill slot space               */
    SC_RegAlloc *alloc;         /* the singleton allocator instance        */
    const SC_TargetDesc *target; /* the active description                 */
} SC_RaFixture;

/*
 * The 14 allocatable width 8 register views of the x86-64
 * description: 16 general purpose families minus the reserved stack
 * and frame pointer roots. A target fact, asserted by name here.
 */
static const SC_ResourceId sc_ra_gpr_roots[14] = {
    SC_RES_RAX, SC_RES_RCX, SC_RES_RDX, SC_RES_RBX,
    SC_RES_RSI, SC_RES_RDI, SC_RES_R8, SC_RES_R9,
    SC_RES_R10, SC_RES_R11, SC_RES_R12, SC_RES_R13,
    SC_RES_R14, SC_RES_R15
};

static bool sc_ra_setup(SC_RaFixture *fx)
{
    SC_String temp_dir;
    SC_String function_name;

    if (mkdir("build", 0775) != 0 && errno != EEXIST) {
        return false;
    }
    if (sc_arena_init(&fx->arena, 0u, 0u) != SC_OK) {
        return false;
    }
    if (sc_target_active() == NULL && sc_target_activate() != SC_OK) {
        sc_arena_destroy(&fx->arena);
        return false;
    }
    fx->target = sc_target_active();
    temp_dir.data = "build";
    temp_dir.length = 5u;
    function_name.data = "ra_test";
    function_name.length = 7u;
    if (sc_spool_create(&fx->spool, temp_dir, function_name, 1u,
                        sc_target_fingerprint(fx->target),
                        &fx->arena) != SC_OK) {
        sc_arena_destroy(&fx->arena);
        return false;
    }
    if (sc_spool_set_target(fx->spool, fx->target) != SC_OK) {
        sc_spool_destroy(fx->spool);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    if (sc_regalloc_create(&fx->alloc, fx->spool, fx->target,
                           &fx->arena) != SC_OK) {
        sc_spool_destroy(fx->spool);
        sc_arena_destroy(&fx->arena);
        return false;
    }
    return true;
}

static void sc_ra_teardown(SC_RaFixture *fx)
{
    sc_regalloc_destroy(fx->alloc);
    sc_spool_destroy(fx->spool);
    sc_arena_destroy(&fx->arena);
}

/* A register resident live value descriptor for one resource view. */
static SC_Value sc_ra_reg_value(SC_ResourceId resource)
{
    SC_Value value;

    value.type_id = 0u;
    value.location = (int32_t)resource;
    value.escape_value_node = SC_ESCAPE_NODE_NONE;
    value.object_node = SC_ESCAPE_NODE_NONE;
    value.kind = (uint8_t)SC_LOC_REGISTER;
    value.flags = 0u;
    value.reserved = 0u;
    value.u.scalar = (uint64_t)resource;
    return value;
}

/*
 * Fills live with the 14 allocatable width 8 roots. keep may be
 * NULL (no position kept) or an array of 14 flag bytes.
 */
static void sc_ra_fill_gprs(SC_Value *live, uint8_t *keep)
{
    size_t i;

    for (i = 0u; i < 14u; ++i) {
        live[i] = sc_ra_reg_value(sc_ra_gpr_roots[i]);
        if (keep != NULL) {
            keep[i] = 0u;
        }
    }
}

/* --- move recorder ------------------------------------------------------ */

/*
 * Records every callback move so tests can assert the emitted
 * descriptor shapes, the slot ids, the access widths, and the
 * deterministic victim order. fail_at_call is 1 based; the call at
 * that index returns fail_status.
 */
#define SC_RA_MAX_MOVES 8u

typedef struct {
    uint32_t calls;
    SC_Value dst[SC_RA_MAX_MOVES];
    SC_Value src[SC_RA_MAX_MOVES];
    uint8_t widths[SC_RA_MAX_MOVES];
    SC_Status fail_status;
    uint32_t fail_at_call;
} SC_RaMoves;

static SC_RaMoves sc_ra_moves;

static void sc_ra_moves_reset(SC_Status fail_status, uint32_t fail_at_call)
{
    sc_ra_moves.calls = 0u;
    sc_ra_moves.fail_status = fail_status;
    sc_ra_moves.fail_at_call = fail_at_call;
}

static SC_Status sc_ra_move_cb(void *context, uint8_t width_bytes,
                               const SC_Value *dst, const SC_Value *src)
{
    (void)context; /* the recorder is file scope state */
    if (sc_ra_moves.calls < SC_RA_MAX_MOVES) {
        sc_ra_moves.dst[sc_ra_moves.calls] = *dst;
        sc_ra_moves.src[sc_ra_moves.calls] = *src;
        sc_ra_moves.widths[sc_ra_moves.calls] = width_bytes;
    }
    ++sc_ra_moves.calls;
    if ((sc_ra_moves.fail_at_call != 0u) &&
        (sc_ra_moves.calls == sc_ra_moves.fail_at_call)) {
        return sc_ra_moves.fail_status;
    }
    return SC_OK;
}

/* --- lifecycle and argument validation ---------------------------------- */

/*
 * Create and destroy lifecycle: counters start at zero, a second
 * create reinitializes the singleton (the interner pattern), destroy
 * accepts NULL and repeated calls.
 */
static void create_destroy_lifecycle(void)
{
    SC_RaFixture fx;
    SC_RegAlloc *second = NULL;
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_reloads(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 0u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(fx.alloc), 1u);

    /* Create while live reinitializes: same singleton, zeroed
     * counters (the documented instance model). */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_create(&second, fx.spool, fx.target,
                                     &fx.arena),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT(second == fx.alloc);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(fx.alloc), 0u);

    sc_regalloc_destroy(NULL);
    sc_regalloc_destroy(fx.alloc);
    sc_regalloc_destroy(fx.alloc); /* repeated destroy is harmless */
    sc_ra_teardown(&fx);
}

/* NULL arguments are rejected by create; accessors tolerate NULL. */
static void create_null_rejects(void)
{
    SC_RaFixture fx;
    SC_RegAlloc *alloc = NULL;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_create(NULL, fx.spool, fx.target, &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_create(&alloc, NULL, fx.target, &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_create(&alloc, fx.spool, NULL, &fx.arena),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_create(&alloc, fx.spool, fx.target, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT(alloc == NULL);

    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_reloads(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(NULL), 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(NULL, sc_ra_move_cb, NULL),
        (uint64_t)SC_INVALID_ARGUMENT);

    sc_ra_teardown(&fx);
}

/* Request argument validation: NULL allocator or output, zero
 * width, and a NULL live array with a nonzero count. */
static void request_null_rejects(void)
{
    SC_RaFixture fx;
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(NULL, 8u, 0u, NULL, 0u, NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, NULL, 0u, NULL,
                                      NULL),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 0u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, NULL, 2u, NULL,
                                      &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* A NULL live array with a zero count is an empty live set. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);

    sc_ra_teardown(&fx);
}

/*
 * Widths outside the M5 profile (1, 2, 4, 8) are SC_ERROR with the
 * diagnostic left to the caller; width 0 is SC_INVALID_ARGUMENT.
 */
static void request_bad_widths(void)
{
    SC_RaFixture fx;
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 3u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_ERROR);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 5u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_ERROR);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 16u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_ERROR);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 0u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/* --- free discovery ------------------------------------------------------ */

/*
 * With an empty live set each width returns the FIRST member of its
 * class in description order (design 5.5.3 first fit; the ids are
 * pinned by src/target_x86_64.h). The scan stops at the first
 * examination.
 */
static void first_member_each_width(void)
{
    SC_RaFixture fx;
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 1u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 1u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_AL);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 2u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_AX);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 4u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_EAX);

    /* Four requests examined one candidate each. */
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(fx.alloc), 4u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_reloads(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/*
 * One live value in the first member's resource makes the next
 * request return the SECOND class member (design 5.5.4: the live
 * descriptors are the occupancy record).
 */
static void conflict_avoidance_second_member(void)
{
    SC_RaFixture fx;
    SC_Value live[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    live[0] = sc_ra_reg_value(SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/*
 * A live value in the EAX view (bits 0..31) occupies the whole RAX
 * family for a width 8 request through the view overlap conflict
 * relation (design 5.5.4): RAX is blocked and the request returns
 * RCX. No spill happens because a free candidate exists (design
 * 5.5.5: spilling only when no unoccupied candidate exists).
 */
static void alias_eax_blocks_rax(void)
{
    SC_RaFixture fx;
    SC_Value live[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    live[0] = sc_ra_reg_value(SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/*
 * The AH view (bits 8..15) blocks the AX, EAX, and RAX requests
 * through bit range overlap, but not an AL request (bits 0..7 are
 * disjoint from bits 8..15). All four widths are asserted.
 */
static void alias_ah_blocks_views(void)
{
    SC_RaFixture fx;
    SC_Value live[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    live[0] = sc_ra_reg_value(SC_RES_AH);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 4u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_ECX);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 2u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_CX);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 1u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_AL);

    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    sc_ra_teardown(&fx);
}

/*
 * Live values in non register locations never constrain the choice
 * (design 5.5.4): an immediate, a spilled stack value, and a memory
 * lvalue leave the first member free.
 */
static void non_register_live_ignored(void)
{
    SC_RaFixture fx;
    SC_Value live[3];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    live[0] = sc_ra_reg_value(SC_RES_RAX);
    live[0].kind = (uint8_t)SC_LOC_IMMEDIATE;
    live[0].location = -1;
    live[0].u.scalar = 42u;

    live[1] = sc_ra_reg_value(SC_RES_RAX);
    live[1].kind = (uint8_t)SC_LOC_STACK; /* a previously spilled value */
    live[1].location = 7;
    live[1].u.slot = 7u;

    live[2] = sc_ra_reg_value(SC_RES_RCX);
    live[2].kind = (uint8_t)SC_LOC_MEMORY; /* an addressable object */
    live[2].location = -1;

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 3u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 1u);

    sc_ra_teardown(&fx);
}

/* --- want_resource ------------------------------------------------------- */

/*
 * A specific want is honored when free: the request returns it and
 * the membership scan counted exactly up to its position.
 */
static void want_free_honored(void)
{
    SC_RaFixture fx;
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_RCX, NULL, 0u,
                                      NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/*
 * A want occupied by a non kept live value is made free by spilling
 * exactly that value through the move callback; the victim
 * descriptor in the caller's array is updated in place to the spill
 * location.
 */
static void want_spills_nonkept_conflict(void)
{
    SC_RaFixture fx;
    SC_Value live[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    live[0] = sc_ra_reg_value(SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_RCX, live, 1u,
                                      NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);

    /* One spill move: destination is the spill slot, source is the
     * victim's register, at the victim's own width. */
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[0].kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[0].location,
                          (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.dst[0].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.widths[0], 8u);

    /* The victim mutation contract: the descriptor in the caller's
     * array now names the spill slot in both location fields. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].location,
                          (uint64_t)sc_ra_moves.dst[0].location);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].u.slot,
                          (uint64_t)sc_ra_moves.dst[0].u.slot);

    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_reloads(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(fx.spool), 0u);

    sc_ra_teardown(&fx);
}

/*
 * A want whose conflict is a KEPT live value is rejected with
 * SC_LIMIT_EXCEEDED: kept values never spill, nothing is emitted,
 * and the caller falls back to materializing the result elsewhere.
 */
static void want_kept_conflict_rejected(void)
{
    SC_RaFixture fx;
    SC_Value live[1];
    uint8_t keep[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    live[0] = sc_ra_reg_value(SC_RES_RCX);
    keep[0] = 1u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_RCX, live, 1u,
                                      keep, &out),
        (uint64_t)SC_LIMIT_EXCEEDED);
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].location,
                          (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/*
 * A want that is not a member of the width's class, or that is the
 * stack pointer, the frame pointer, or a view of their families, is
 * SC_INVALID_ARGUMENT (the defensive family rule keeps a partial
 * view of a special register from ever being handed out).
 */
static void want_illegal_rejected(void)
{
    SC_RaFixture fx;
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    /* EAX is a width 4 view: not a member of the width 8 class. The
     * membership scan examines every member before rejecting. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_EAX, NULL, 0u,
                                      NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 16u);

    /* The reserved stack pointer root. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_RSP, NULL, 0u,
                                      NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* The reserved frame pointer root. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_RBP, NULL, 0u,
                                      NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    /* A low byte view of the stack pointer family. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 1u, SC_RES_SPL, NULL, 0u,
                                      NULL, &out),
        (uint64_t)SC_INVALID_ARGUMENT);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/* --- demand driven spilling --------------------------------------------- */

/*
 * With every allocatable width 8 resource occupied by a live value,
 * one more request spills exactly one victim: the cheapest (and
 * lowest id on ties) conflicting value of the first freeable
 * candidate in class order, which is RAX itself. The freed resource
 * is returned, the victim is updated in place, the spool counters
 * advance, and every other live value is untouched.
 */
static void spill_when_all_full(void)
{
    SC_RaFixture fx;
    SC_Value live[14];
    SC_ResourceId out = SC_RESOURCE_INVALID;
    size_t i;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    sc_ra_fill_gprs(live, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);

    /* Exactly one spill store, register RAX to a fresh slot. */
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[0].kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[0].location,
                          (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.dst[0].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.widths[0], 8u);

    /* The victim descriptor mutated to the spill slot. */
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].location,
                          (uint64_t)sc_ra_moves.dst[0].location);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].u.slot,
                          (uint64_t)sc_ra_moves.dst[0].u.slot);

    /* Every other live value keeps its register. */
    for (i = 1u; i < 14u; ++i) {
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].kind,
                              (uint64_t)SC_LOC_REGISTER);
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].location,
                              (uint64_t)sc_ra_gpr_roots[i]);
    }

    /* Diagnostics and counters: all 16 class members were examined
     * (the reserved roots are examined and skipped), one victim was
     * considered, one spill was emitted, no reloads. */
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 16u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(fx.alloc), 16u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_reloads(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(fx.spool), 1u);

    sc_ra_teardown(&fx);
}

/*
 * Deterministic tie break: two equal cost victims of one candidate
 * spill in ascending resource id order. The live set occupies every
 * allocatable width 8 root, and the first freeable candidate (RAX)
 * additionally conflicts with live values in the AX (id 37) and EAX
 * (id 53) views of the same family, which carry identical ABI flag
 * treatment (both are partial views of one family), so their costs
 * tie. AX spills first. Each spill uses the victim's own width (2
 * and 4 bytes).
 */
static void spill_tie_break_lowest_id(void)
{
    SC_RaFixture fx;
    SC_Value live[15];
    SC_ResourceId out = SC_RESOURCE_INVALID;
    size_t i;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    live[0] = sc_ra_reg_value(SC_RES_AX);
    live[1] = sc_ra_reg_value(SC_RES_EAX);
    for (i = 0u; i < 13u; ++i) {
        live[i + 2u] = sc_ra_reg_value(sc_ra_gpr_roots[i + 1u]);
    }
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 15u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);

    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[0].location,
                          (uint64_t)SC_RES_AX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[1].location,
                          (uint64_t)SC_RES_EAX);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.widths[0], 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.widths[1], 4u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[1].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 2u);

    sc_ra_teardown(&fx);
}

/*
 * A kept value is never spilled and its candidate is skipped: with
 * the only conflicting value kept, the request takes the next free
 * candidate and emits nothing.
 */
static void kept_skips_to_next_candidate(void)
{
    SC_RaFixture fx;
    SC_Value live[1];
    uint8_t keep[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    live[0] = sc_ra_reg_value(SC_RES_RAX);
    keep[0] = 1u;
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 1u, keep,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 2u);

    sc_ra_teardown(&fx);
}

/*
 * A zero keep mask behaves exactly like no mask: every conflicting
 * value is a spill candidate, so the full register file spills one
 * victim for the next request.
 */
static void zero_keep_mask_spills(void)
{
    SC_RaFixture fx;
    SC_Value live[14];
    uint8_t keep[14];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    sc_ra_fill_gprs(live, keep);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, keep,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 1u);

    sc_ra_teardown(&fx);
}

/*
 * A want with two conflicting non kept values spills both, cheapest
 * first with the lowest resource id tie break (AL, id 17, before
 * AH, id 33; both are 8 bit views of the caller clobbered RAX
 * family, so their costs are equal under any family consistent flag
 * convention).
 */
static void want_multi_victim_spills(void)
{
    SC_RaFixture fx;
    SC_Value live[2];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    live[0] = sc_ra_reg_value(SC_RES_AL);
    live[1] = sc_ra_reg_value(SC_RES_AH);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, SC_RES_RAX, live, 2u,
                                      NULL, &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[0].location,
                          (uint64_t)SC_RES_AL);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.src[1].location,
                          (uint64_t)SC_RES_AH);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.widths[0], 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.widths[1], 1u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[1].kind,
                          (uint64_t)SC_LOC_STACK);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 2u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 1u);

    sc_ra_teardown(&fx);
}

/* --- counters and failure paths ------------------------------------------ */

/*
 * The scan deepens with the occupied prefix of the class: one live
 * value examines two candidates, two examine three. The cumulative
 * candidates counter is the sum.
 */
static void counters_grow_with_live(void)
{
    SC_RaFixture fx;
    SC_Value live[2];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    live[0] = sc_ra_reg_value(SC_RES_RAX);
    live[1] = sc_ra_reg_value(SC_RES_RCX);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, NULL, 0u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 1u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 2u);

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 2u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RDX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 3u);

    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_candidates(fx.alloc), 6u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 0u);

    sc_ra_teardown(&fx);
}

/*
 * When every legal candidate's only conflicts are kept values, no
 * candidate can be freed: the controlled resource failure of design
 * 5.5.5 (SC_OUT_OF_MEMORY). Nothing is emitted and no live value is
 * dropped or mutated.
 */
static void all_kept_out_of_memory(void)
{
    SC_RaFixture fx;
    SC_Value live[14];
    uint8_t keep[14];
    SC_ResourceId out = SC_RESOURCE_INVALID;
    size_t i;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    sc_ra_fill_gprs(live, keep);
    for (i = 0u; i < 14u; ++i) {
        keep[i] = 1u;
    }
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, keep,
                                      &out),
        (uint64_t)SC_OUT_OF_MEMORY);
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_victims(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_last_scan_steps(fx.alloc), 16u);
    for (i = 0u; i < 14u; ++i) {
        SC_TEST_ASSERT_EQ_U64((uint64_t)live[i].kind,
                              (uint64_t)SC_LOC_REGISTER);
    }

    sc_ra_teardown(&fx);
}

/*
 * A request that needs a spill with no move emitter registered
 * fails with SC_ERROR and emits nothing; a request that finds a
 * free candidate needs no emitter at all.
 */
static void spill_without_callback(void)
{
    SC_RaFixture fx;
    SC_Value live[14];
    SC_Value one[1];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_fill_gprs(live, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_ERROR);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_REGISTER);

    /* A free candidate needs no emitter. */
    one[0] = sc_ra_reg_value(SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, one, 1u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RCX);

    /* Registering the emitter lets the same full live set succeed. */
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 1u);

    sc_ra_teardown(&fx);
}

/*
 * A failing callback propagates its status unchanged: the spill is
 * not counted, the victim keeps its register, and the allocated
 * slot is released, so the next successful spill reuses the very
 * same slot id (the spool's reuse counter advances).
 */
static void callback_failure_propagates(void)
{
    SC_RaFixture fx;
    SC_Value live[14];
    SC_ResourceId out = SC_RESOURCE_INVALID;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_IO_ERROR, 1u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    sc_ra_fill_gprs(live, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_IO_ERROR);
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 1u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 0u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].kind,
                          (uint64_t)SC_LOC_REGISTER);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].location,
                          (uint64_t)SC_RES_RAX);
    /* The slot was allocated for the failed store and released. */
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_allocated(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(fx.spool), 0u);

    /* The retry succeeds and reuses the released slot id. */
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_ra_moves.calls, 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)sc_ra_moves.dst[1].location,
                          (uint64_t)sc_ra_moves.dst[0].location);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 1u);

    sc_ra_teardown(&fx);
}

/*
 * Slot reuse after value death (the M5 engine protocol): the engine
 * releases the spilled value's slot through the spool when the
 * value dies, and the next spill hands the same slot out again.
 */
static void slot_reuse_after_release(void)
{
    SC_RaFixture fx;
    SC_Value live[14];
    SC_ResourceId out = SC_RESOURCE_INVALID;
    uint32_t released_slot;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    sc_ra_moves_reset(SC_OK, 0u);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_set_move_emitter(fx.alloc, sc_ra_move_cb,
                                               NULL),
        (uint64_t)SC_OK);
    sc_ra_fill_gprs(live, NULL);
    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 1u);
    released_slot = live[0].u.slot;

    /* The engine drops the spilled value and releases its slot. */
    sc_spool_spill_slot_release(fx.spool, released_slot);
    live[0] = sc_ra_reg_value(SC_RES_RAX); /* the family is occupied again */

    SC_TEST_ASSERT_EQ_U64(
        (uint64_t)sc_regalloc_request(fx.alloc, 8u, 0u, live, 14u, NULL,
                                      &out),
        (uint64_t)SC_OK);
    SC_TEST_ASSERT_EQ_U64((uint64_t)out, (uint64_t)SC_RES_RAX);
    SC_TEST_ASSERT_EQ_U64(sc_regalloc_stat_spills(fx.alloc), 2u);
    SC_TEST_ASSERT_EQ_U64((uint64_t)live[0].u.slot,
                          (uint64_t)released_slot);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slots_reused(fx.spool), 1u);
    SC_TEST_ASSERT_EQ_U64(sc_spool_spill_slot_peak(fx.spool), 1u);

    sc_ra_teardown(&fx);
}

/*
 * The class status contract: a supported width whose class the
 * description lacks rejects with SC_LIMIT_EXCEEDED. The compiled in
 * x86-64 description defines classes for all four supported widths,
 * so the rejection half of the loop is exercised only by a
 * description that omits a width class; the success half verifies
 * every width the description does serve.
 */
static void class_limit_when_width_missing(void)
{
    SC_RaFixture fx;
    static const uint8_t widths[4] = { 1u, 2u, 4u, 8u };
    size_t i;

    SC_TEST_ASSERT(sc_ra_setup(&fx));
    for (i = 0u; i < 4u; ++i) {
        uint32_t class_id =
            sc_target_class_for_width(fx.target, widths[i]);
        SC_ResourceId out = SC_RESOURCE_INVALID;
        SC_Status status = sc_regalloc_request(fx.alloc, widths[i], 0u,
                                               NULL, 0u, NULL, &out);
        if (class_id == UINT32_MAX) {
            SC_TEST_ASSERT_EQ_U64((uint64_t)status,
                                  (uint64_t)SC_LIMIT_EXCEEDED);
        } else {
            SC_TEST_ASSERT_EQ_U64((uint64_t)status, (uint64_t)SC_OK);
        }
    }

    sc_ra_teardown(&fx);
}

/* --- table --------------------------------------------------------------- */

const SC_Test sc_regalloc_test_table[] = {
    { "regalloc/create_destroy_lifecycle", create_destroy_lifecycle },
    { "regalloc/create_null_rejects", create_null_rejects },
    { "regalloc/request_null_rejects", request_null_rejects },
    { "regalloc/request_bad_widths", request_bad_widths },
    { "regalloc/first_member_each_width", first_member_each_width },
    { "regalloc/conflict_avoidance_second_member",
      conflict_avoidance_second_member },
    { "regalloc/alias_eax_blocks_rax", alias_eax_blocks_rax },
    { "regalloc/alias_ah_blocks_views", alias_ah_blocks_views },
    { "regalloc/non_register_live_ignored", non_register_live_ignored },
    { "regalloc/want_free_honored", want_free_honored },
    { "regalloc/want_spills_nonkept_conflict",
      want_spills_nonkept_conflict },
    { "regalloc/want_kept_conflict_rejected",
      want_kept_conflict_rejected },
    { "regalloc/want_illegal_rejected", want_illegal_rejected },
    { "regalloc/spill_when_all_full", spill_when_all_full },
    { "regalloc/spill_tie_break_lowest_id", spill_tie_break_lowest_id },
    { "regalloc/kept_skips_to_next_candidate",
      kept_skips_to_next_candidate },
    { "regalloc/zero_keep_mask_spills", zero_keep_mask_spills },
    { "regalloc/want_multi_victim_spills", want_multi_victim_spills },
    { "regalloc/counters_grow_with_live", counters_grow_with_live },
    { "regalloc/all_kept_out_of_memory", all_kept_out_of_memory },
    { "regalloc/spill_without_callback", spill_without_callback },
    { "regalloc/callback_failure_propagates", callback_failure_propagates },
    { "regalloc/slot_reuse_after_release", slot_reuse_after_release },
    { "regalloc/class_limit_when_width_missing",
      class_limit_when_width_missing },
};

const size_t sc_regalloc_test_table_count =
    sizeof(sc_regalloc_test_table) / sizeof(sc_regalloc_test_table[0]);
