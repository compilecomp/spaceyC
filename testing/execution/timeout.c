/*
 * testing/execution/timeout.c — deadline state and the one-shot
 * SIGKILL escalation policy. The policy itself is documented in
 * timeout.h; this file drives only platform_internal primitives
 * (no OS header is included here).
 */

#include "testing/execution/timeout.h"

#include "testing/platform/platform_internal.h"

void timeout_init(TimeoutState *state, uint64_t timeout_ms,
                  uint64_t start_ms)
{
    if (timeout_ms != 0u) {
        state->deadline_ms = start_ms + timeout_ms;
    } else {
        state->deadline_ms = TIMEOUT_NONE_MS;
    }
    state->killed = false;
    state->killed_ms = 0u;
    state->kill_error = 0;
}

bool timeout_should_kill(const TimeoutState *state, uint64_t now_ms)
{
    return state->deadline_ms != TIMEOUT_NONE_MS && !state->killed &&
           now_ms >= state->deadline_ms;
}

bool timeout_expired(const TimeoutState *state, uint64_t now_ms)
{
    return state->deadline_ms != TIMEOUT_NONE_MS &&
           now_ms >= state->deadline_ms;
}

bool timeout_grace_elapsed(const TimeoutState *state, uint64_t now_ms)
{
    if (!state->killed) {
        return false;
    }
    return now_ms - state->killed_ms >= (uint64_t)TIMEOUT_GRACE_MS;
}

uint32_t timeout_remaining_ms(const TimeoutState *state, uint64_t now_ms,
                              uint32_t limit)
{
    uint64_t remaining;

    if (state->deadline_ms == TIMEOUT_NONE_MS) {
        return limit;
    }
    if (now_ms >= state->deadline_ms) {
        return 0u;
    }
    remaining = state->deadline_ms - now_ms;
    if (remaining > (uint64_t)limit) {
        return limit;
    }
    return (uint32_t)remaining;
}

bool timeout_escalate(TimeoutState *state, int pid, uint64_t now_ms,
                      int *err)
{
    int local_err = 0;

    if (!timeout_should_kill(state, now_ms)) {
        return false;
    }
    /* One SIGKILL to the whole group; the shot is never retried.
     * A FAILED kill (review board W4-R2 F4: e.g. EPERM after a
     * setuid exec) is recorded in kill_error and killed stays false,
     * so the collect path never rests on "SIGKILL guarantees the
     * child terminates" for a child that was never signalled. */
    if (platform_internal_kill_group(pid, &local_err) != 0) {
        state->kill_error = local_err;
        if (err != NULL) {
            *err = local_err;
        }
        return false;
    }
    state->killed = true;
    state->killed_ms = now_ms;
    return true;
}

int timeout_collect_killed(TimeoutState *state, int pid, int *exit_code,
                           int *signal_number, int *state_out, int *err)
{
    uint32_t waited_ms = 0u;
    int local_err = 0;
    int rc;

    (void)state; /* the caller guarantees the child was SIGKILLed */

    /* Bounded non-blocking collection during the grace period. The
     * platform reap helper retries EINTR internally. */
    for (;;) {
        rc = platform_internal_reap_nohang(pid, exit_code, signal_number,
                                           state_out, &local_err);
        if (rc != 0) {
            if (err != NULL) {
                *err = local_err;
            }
            return -1;
        }
        if (*state_out != 0) {
            return 0; /* collected (or already gone) */
        }
        if (waited_ms >= TIMEOUT_GRACE_MS) {
            break;
        }
        platform_internal_sleep_ms(TIMEOUT_POLL_SLEEP_MS);
        waited_ms += TIMEOUT_POLL_SLEEP_MS;
    }

    /*
     * Grace elapsed: one blocking waitpid. Safe ONLY because the
     * caller reaches here with killed == true (the escalate path now
     * refuses to claim a kill that failed; review board W4-R2 F4).
     */
    if (!state->killed) {
        /* The kill failed (escalate recorded the errno): classify
         * the loss of supervision honestly instead of hanging on a
         * child that was never signalled. */
        if (err != NULL) {
            *err = state->kill_error;
        }
        return -1;
    }
    rc = platform_internal_wait_blocking(pid, exit_code, signal_number,
                                         state_out, &local_err);
    if (rc != 0) {
        if (err != NULL) {
            *err = local_err;
        }
        return -1;
    }
    return 0;
}
