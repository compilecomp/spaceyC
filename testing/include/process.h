#ifndef TESTING_PROCESS_H
#define TESTING_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "test_types.h"

/*
 * Process supervision interface
 * (c23-compiler-testing-architecture.md section 6).
 *
 * Invariants enforced by this layer:
 *  - arguments are passed as an argv array; no shell string exists;
 *  - stdout and stderr are drained concurrently (poll loop), so no
 *    pipe can fill and deadlock the child;
 *  - captured output is bounded (max_stdout_bytes/max_stderr_bytes)
 *    and truncation is reported, never silent;
 *  - timeouts use the monotonic clock and terminate the child's
 *    whole process group;
 *  - spawn errors are distinct from a child that exits nonzero;
 *  - every pipe, process, and descriptor is cleaned up on every exit
 *    path, including timeout and spawn failure.
 */

typedef struct {
    const char *executable;     /* borrowed; resolved path or name */
    char *const *argv;          /* borrowed; argv[0] included, NULL
                                   terminated */
    char *const *envp;          /* NULL: inherit the harness
                                   environment */
    const char *working_directory; /* borrowed; NULL: current dir */
    uint64_t timeout_ms;        /* 0: no timeout (never used by the
                                   runner; every job is bounded) */
    size_t max_stdout_bytes;    /* capture bound; SIZE_T_MAX unbounded
                                   (never used by the runner) */
    size_t max_stderr_bytes;
} ProcessSpec;

typedef enum {
    PROCESS_EXITED = 0,
    PROCESS_SIGNALED,
    PROCESS_TIMED_OUT,
    PROCESS_SPAWN_ERROR
} ProcessTermination;

typedef struct {
    ProcessTermination termination;
    int exit_code;
    int signal_number;
    int spawn_error;            /* errno value for SPAWN_ERROR */
    bool output_truncated;
    char *stdout_data;          /* owned; NUL terminated for display;
                                   size excludes the terminator */
    size_t stdout_size;
    char *stderr_data;          /* owned */
    size_t stderr_size;
    uint64_t duration_ms;
} ProcessOutput;

/*
 * Spawns and supervises one process. Never returns failure for an
 * unsuccessful child: every child outcome is represented in the
 * ProcessOutput. The only failure mode is the caller's: NULL spec
 * or NULL argv/argv[0] returns a zeroed PROCESS_SPAWN_ERROR output.
 * The caller destroys the output.
 */
ProcessOutput process_spawn(const ProcessSpec *spec);

/* Frees both owned buffers and zeroes the record. */
void process_output_destroy(ProcessOutput *output);

/* ------------------------------------------------------------------ */
/* Bounded concurrency pool (architecture sections 9, 6)               */
/* ------------------------------------------------------------------ */

/*
 * The scheduler is a single threaded poll loop (no threads: the
 * concurrency bound is the pool's child limit, recorded in
 * plan.md). A pool holds at most max_children in flight processes,
 * drains every pipe continuously, enforces each child's timeout,
 * and hands finished children back one at a time.
 */
typedef struct ProcessPool ProcessPool;

ProcessPool *process_pool_create(size_t max_children);
void process_pool_destroy(ProcessPool *pool);

/* Number of children currently in flight. */
size_t process_pool_active(const ProcessPool *pool);

/* Free capacity: max_children minus active. */
size_t process_pool_free(const ProcessPool *pool);

/*
 * Spawns one child into a free slot, remembering tag (the job id)
 * and the spec's timeout. Returns false when the pool is full, the
 * spawn fails, or an argument is NULL; a spawn failure is also
 * reported through process_pool_reap as a PROCESS_SPAWN_ERROR output
 * with the tag, so the caller never loses a job.
 */
bool process_pool_spawn(ProcessPool *pool, const ProcessSpec *spec,
                        uint64_t tag);

/*
 * Advances every in flight child (non blocking pipe drain, timeout
 * enforcement, SIGKILL escalation after the grace period) and
 * returns one finished child through out/tag. Returns true when a
 * child was reaped; false when all children are still running
 * (wait_ms bounds the poll; 0 returns immediately). out is zeroed
 * and owned by the caller on true.
 */
bool process_pool_reap(ProcessPool *pool, int wait_ms,
                       ProcessOutput *out, uint64_t *tag);

/*
 * Kills every in flight child (process group SIGKILL) and discards
 * them. Used on fatal harness errors and cancellation; the outputs
 * are not delivered.
 */
void process_pool_cancel_all(ProcessPool *pool);

#endif
