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
    /* One SIGKILL to the whole group; the result is recorded but the
     * shot is never retried (killed is set before the call so an
     * EINTR-ish repeat cannot double-fire). */
    state->killed = true;
    state->killed_ms = now_ms;
    if (platform_internal_kill_group(pid, &local_err) != 0) {
        if (err != NULL) {
            *err = local_err;
        }
    }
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

    /* Grace elapsed: one blocking waitpid (SIGKILL guarantees the
     * child terminates). */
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
