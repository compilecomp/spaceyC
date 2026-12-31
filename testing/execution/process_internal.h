#ifndef TESTING_EXECUTION_PROCESS_INTERNAL_H
#define TESTING_EXECUTION_PROCESS_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "testing/include/process.h"

/*
 * Internal spawn extensions (runner-facing; NOT part of the frozen
 * public process.h).
 *
 * The frozen ProcessSpec has no resource-policy field, so the
 * EXECUTE-class rlimit set (architecture section 6: apply execution
 * limits to generated programs) rides on this internal request
 * struct. The public process_spawn/process_pool_spawn compile and
 * supervise compiler-class children without rlimits; the runner uses
 * the request forms for EXECUTE jobs (generated binaries), which get
 * RLIMIT_CPU (timeout seconds + 2), RLIMIT_FSIZE 64 MiB,
 * RLIMIT_NOFILE 256, and RLIMIT_AS 2 GiB. Compile children receive
 * no RLIMIT_AS because compilers legitimately map large arenas (see
 * process_posix.c for the full documented policy).
 */

typedef struct {
    ProcessSpec spec;      /* borrowed fields, as documented */
    bool apply_rlimits;    /* true: EXECUTE-class rlimit policy */
} ProcessSpawnRequest;

/* Synchronous full supervision with an explicit rlimit policy. */
ProcessOutput process_spawn_request(const ProcessSpawnRequest *request);

/* Pool spawn with an explicit rlimit policy. */
bool process_pool_spawn_request(ProcessPool *pool,
                                const ProcessSpawnRequest *request,
                                uint64_t tag);

#endif
