#ifndef TESTING_EXECUTION_TIMEOUT_H
#define TESTING_EXECUTION_TIMEOUT_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Deadline computation and SIGKILL escalation policy
 * (c23-compiler-testing-architecture.md section 6: enforce the
 * timeout with the monotonic clock and terminate the child's whole
 * process group).
 *
 * Escalation policy (one shot, then bounded collection):
 *  1. When the per-child monotonic deadline passes, the child's
 *     process group receives exactly ONE SIGKILL (a group kill, so
 *     grandchildren die too; the deadline can never fire twice for a
 *     child because TimeoutState records the shot).
 *  2. A killed child is collected with a bounded waitpid(WNOHANG) +
 *     sleep loop for the grace period (2 ms polls, 1000 ms bound).
 *     Killing happens even while the child ignores SIGTERM: SIGKILL
 *     cannot be blocked, so the group always dies.
 *  3. If the grace period elapses without the child leaving (a
 *     kernel-side corner such as uninterruptible I/O), the caller
 *     falls back to ONE blocking waitpid (EINTR retried): a SIGKILLed
 *     process is guaranteed to terminate, so the wait finishes.
 *
 * All times are monotonic milliseconds from platform_monotonic_ms.
 */

#define TIMEOUT_NONE_MS UINT64_MAX

typedef struct {
    uint64_t deadline_ms;   /* TIMEOUT_NONE_MS: no deadline */
    bool killed;            /* the SIGKILL was issued AND SUCCEEDED */
    uint64_t killed_ms;     /* monotonic time of the shot */
    int kill_error;         /* errno when the SIGKILL failed (0: none);
                             * the collect path refuses the blocking
                             * wait while this is set (review board
                             * W4-R2 F4) */
} TimeoutState;

/* Computes the deadline from a timeout_ms spec (0 = none). */
void timeout_init(TimeoutState *state, uint64_t timeout_ms,
                  uint64_t start_ms);

/* True when the deadline passed and no SIGKILL was issued yet. */
bool timeout_should_kill(const TimeoutState *state, uint64_t now_ms);

/* True when the deadline passed (killed or not). */
bool timeout_expired(const TimeoutState *state, uint64_t now_ms);

/* True when the grace period after the SIGKILL elapsed. */
bool timeout_grace_elapsed(const TimeoutState *state, uint64_t now_ms);

/* Remaining milliseconds to the deadline, clamped to [0, limit].
 * limit is returned when no deadline is set. */
uint32_t timeout_remaining_ms(const TimeoutState *state, uint64_t now_ms,
                              uint32_t limit);

/*
 * Issues the one-shot group SIGKILL when the deadline passed and the
 * shot was not fired yet. Returns true when the kill was issued by
 * THIS call (the caller records the timed-out outcome). err receives
 * the errno value when the kill fails.
 */
bool timeout_escalate(TimeoutState *state, int pid, uint64_t now_ms,
                      int *err);

/*
 * Bounded collection after the grace period: waitpid(WNOHANG) + sleep
 * loop (2 ms, bounded by the grace bound), then one blocking waitpid
 * with EINTR retry. Fills exit_code/signal_number/state (see
 * platform_internal_reap_nohang state values) and returns 0, or -1
 * with the errno value in *err. Used only for children that were
 * SIGKILLed; never called for a normally running child.
 */
int timeout_collect_killed(TimeoutState *state, int pid, int *exit_code,
                           int *signal_number, int *state_out,
                           int *err);

/* Escalation timing constants (documented policy). */
#define TIMEOUT_GRACE_MS ((uint32_t)1000u)
#define TIMEOUT_POLL_SLEEP_MS ((uint32_t)2u)

#endif
