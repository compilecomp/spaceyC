#ifndef TESTING_EXECUTION_WORKSPACE_H
#define TESTING_EXECUTION_WORKSPACE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Per-job isolated workspaces (architecture sections 9, 10, 14):
 * artifacts_root/runs/<run-id>/jobs/job-<NNNNNN>/ created recursively,
 * one workspace per job, never shared between jobs, and removed
 * together with everything below it on cleanup. run_id must be a
 * single path component (the runner owns its construction).
 *
 * Command metadata: the runner records the exact argument vector of
 * every executed command in command.txt, one argv element per line
 * (newline separated, NUL-free by construction of argv). This is the
 * deliberate plain-text form: argv is machine written and machine
 * read, and no shell string exists anywhere.
 */

#define WORKSPACE_PATH_MAX ((size_t)4096u)

/*
 * Creates the job workspace directory. dir_out receives the path
 * (dir_capacity must be at least WORKSPACE_PATH_MAX); returns false
 * when the path does not fit or a directory cannot be created.
 */
bool workspace_create(const char *artifacts_root, const char *run_id,
                      uint64_t job_id, char *dir_out,
                      size_t dir_capacity);

/*
 * Writes (overwrites) the argv as newline-separated lines. One
 * command per workspace: a second call replaces the first (review
 * board W4-R2 F10: the previous "Appends" contract did not match
 * the implementation). The format is diagnostic metadata, not a
 * machine-parsing contract.
 */
bool workspace_write_command(const char *workspace_dir,
                             const char *const *argv, size_t argc);

/* Writes one capture artifact (stdout.txt, stderr.txt, ...). */
bool workspace_write_capture(const char *workspace_dir, const char *name,
                             const char *data, size_t size);

/* Deletes the workspace tree; missing entries count as removed. */
bool workspace_remove(const char *workspace_dir);

#endif
