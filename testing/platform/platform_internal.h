#ifndef TESTING_PLATFORM_PLATFORM_INTERNAL_H
#define TESTING_PLATFORM_PLATFORM_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scstd/arena.h"
#include "testing/include/platform.h"

/*
 * Raw native primitive interface (the boundary this wave chose).
 *
 * testing/platform sources are the only testing files permitted to
 * include
 * host OS headers; everything else in the harness reaches the host
 * through this header. No OS struct type (struct pollfd, struct
 * rlimit, sigset_t, DIR, ...) leaks through: every type below is a
 * plain fd/int/pointer, poll bits are translated mirrors, and every
 * errno is returned as an int value so no consumer needs <errno.h>.
 * The canonical values are exported here (from <errno.h>, which this
 * layer may include) so consumers can compile-time verify their
 * local sentinels (review board W4-R2 F6).
 *
 * Boundary decision (the public process.h API in
 * testing/execution/process.c is the real interface; this header
 * exists only so the execution layer contains no OS headers):
 *
 *  - process_posix.c implements the RAW process primitives: pipes,
 *    fcntl flags, fork, the whole child-side exec path, process-group
 *    setup, group SIGKILL, waitpid (blocking and WNOHANG), poll, and
 *    nanosleep. It does NOT own supervision state.
 *
 *  - testing/execution/process.c owns the supervision loops (the
 *    synchronous poll loop and the pool's non-blocking rounds), the
 *    capture windows, the deadline policy (timeout.c), and the
 *    output ownership protocol. It consumes only the primitives
 *    above, so it compiles without a single host header.
 *
 *  - filesystem_posix.c owns raw descriptor I/O (open/read/write,
 *    opendir/readdir, mkdir, rename, fsync) and clock_posix.c owns
 *    clock_gettime/getenv/getpid; platform.c only dispatches the
 *    frozen platform.h surface onto them. scstd types are NOT host
 *    types, so this header may carry SC_Arena (fsp_read_file's
 *    growing window) without breaking the boundary.
 *
 * Every primitive tolerates EINTR internally (retry) except where a
 * comment says the raw errno is returned.
 */

/* ------------------------------------------------------------------ */
/* Descriptors                                                         */
/* ------------------------------------------------------------------ */

/* Creates a pipe; fds_out[0] is the read end, fds_out[1] the write
 * end. Returns 0 on success, -1 on failure. */
int platform_internal_pipe(int fds_out[2]);

/* Sets O_NONBLOCK. Returns 0 on success, -1 on failure. */
int platform_internal_set_nonblocking(int fd);

/* Sets FD_CLOEXEC. Returns 0 on success, -1 on failure. */
int platform_internal_set_cloexec(int fd);

/* Closes fd; invalid or already closed fds are ignored. Every close on
 * every exit path is funneled through this one helper. */
void platform_internal_close(int fd);

/*
 * Reads once from fd into dst (at most size bytes). *bytes_out
 * receives the count read; 0 means EOF. Returns 0 on success or the
 * errno value on failure (EAGAIN/EWOULDBLOCK: no data right now).
 * EINTR is retried internally. This is the single read primitive the
 * execution layer uses for pipes and capture windows.
 */
int platform_internal_read_fd(int fd, void *dst, size_t size,
                             size_t *bytes_out);

/* ------------------------------------------------------------------ */
/* Owner pages (anonymous mappings; no libc heap exists under testing/) */
/* ------------------------------------------------------------------ */

/*
 * scstd arenas are mmap backed and an SC_Arena control block must
 * live outside the arena's own mappings. The harness never calls
 * malloc/calloc/realloc/free: per-process owner records (capture.c),
 * the process pool, and compiler adapter state live in whole
 * anonymous pages mapped through this pair (the same allocation
 * channel scstd/arena.c uses internally). Size is rounded up to the
 * OS page size.
 */
void *platform_internal_map(size_t size);
void platform_internal_unmap(void *addr, size_t size);

/* ------------------------------------------------------------------ */
/* Child creation and supervision                                      */
/* ------------------------------------------------------------------ */

/* Resource-limit policy for a spawned child (process.c supplies it). */
enum {
    PLATFORM_RLIMITS_NONE = 0,  /* compile class: no rlimits, the
                                   supervision deadline bounds the run */
    PLATFORM_RLIMITS_EXECUTE    /* generated programs: RLIMIT_CPU
                                   (cpu_seconds), RLIMIT_FSIZE 64 MiB,
                                   RLIMIT_NOFILE 256, RLIMIT_AS 2 GiB */
};

/* Forks. Returns the child pid, or -1 with the errno value in *err. */
int platform_internal_fork(int *err);

/*
 * Runs entirely in the child after fork and never returns: dup2s
 * stdout_fd/stderr_fd onto 1 and 2, moves exec_err_fd to descriptor 3
 * and marks it CLOEXEC, closes every descriptor above 3 (close_range
 * where the libc provides it, otherwise a bounded close loop),
 * installs the child process group (setpgid(0,0)), applies the
 * rlimit policy, changes into working_directory when non-NULL, then
 * execv/execve's. On any setup or exec failure the child writes the
 * errno value to descriptor 3 and _exits: 127 exec, 126 chdir, 125
 * rlimit. fd hygiene decision: close_range(4, ~0) on glibc >= 2.34
 * with a close(4..min(table,8192)) fallback, documented in
 * process_posix.c.
 */
_Noreturn void platform_internal_child_exec(const char *executable,
                                  char *const argv[],
                                  char *const envp[],
                                  const char *working_directory,
                                  int stdout_fd, int stderr_fd,
                                  int exec_err_fd,
                                  int rlimit_policy,
                                  uint32_t cpu_seconds);

/*
 * Parent-side group setup: setpgid(pid, pid) immediately after fork
 * (EINTR retried; EACCES is tolerated because it means the child
 * already exec'd after performing its own setpgid(0,0)). Guarantees
 * the group exists before any kill(-pid). Returns 0, or -1 with the
 * errno value in *err.
 */
int platform_internal_set_group_leader(int pid, int *err);

/* SIGKILL to the child's whole process group (kill(-pid)). The parent
 * performs platform_internal_set_group_leader immediately after fork,
 * so -pid is the group. Returns 0, or -1 with the errno value in
 * *err. */
int platform_internal_kill_group(int pid, int *err);

/* Reap results (platform_internal_reap_nohang state values). */
enum {
    PLATFORM_CHILD_RUNNING = 0,
    PLATFORM_CHILD_EXITED,
    PLATFORM_CHILD_SIGNALED,
    PLATFORM_CHILD_GONE /* pid already collected (ECHILD) */
};

/* Non blocking waitpid(WNOHANG). *state is one of the values above;
 * exit_code/signal_number are filled for EXITED/SIGNALED. Returns 0,
 * or -1 with the errno value in *err. */
int platform_internal_reap_nohang(int pid, int *exit_code,
                                  int *signal_number, int *state,
                                  int *err);

/* Blocking waitpid with EINTR retry. Same protocol as reap_nohang.
 * Safe only after the child was SIGKILLed (a killed child always
 * terminates); used by the timeout escalation's final collection. */
int platform_internal_wait_blocking(int pid, int *exit_code,
                                    int *signal_number, int *state,
                                    int *err);

/* ------------------------------------------------------------------ */
/* Polling and sleep                                                   */
/* ------------------------------------------------------------------ */

/* events/revents bits (mirrors of the OS poll bits; translated in
 * process_posix.c so no OS header leaks into consumers). */
#define PLATFORM_POLLIN 0x0001
#define PLATFORM_POLLERR 0x0008
#define PLATFORM_POLLHUP 0x0010
#define PLATFORM_POLLNVAL 0x0020

typedef struct {
    int fd;
    short events;
    short revents;
} PlatformPollFd;

/*
 * Polls up to timeout_ms milliseconds (EINTR retried with the same
 * timeout). Returns the number of entries with revents != 0, or -1
 * with the errno value in *err. Large descriptor sets are processed
 * in bounded stack windows; the caller re-checks its own deadlines
 * after the call.
 */
int platform_internal_poll(PlatformPollFd *fds, size_t count,
                           int timeout_ms, int *err);

/* Sleeps for the given milliseconds (nanosleep, EINTR retried). Used
 * by bounded escalation and collection loops. */
void platform_internal_sleep_ms(uint32_t ms);

/* ------------------------------------------------------------------ */
/* Executable probe                                                    */
/* ------------------------------------------------------------------ */

/* access(path, X_OK): returns 0 when the path names an executable,
 * otherwise the errno value. Compiler adapters use this to produce
 * precise unavailable reasons before spawning. */
int platform_internal_executable_errno(const char *path);

/* ------------------------------------------------------------------ */
/* Platform delegation prototypes (filesystem_posix.c, clock_posix.c) */
/* ------------------------------------------------------------------ */

/*
 * The public platform.h functions are defined in platform.c and
 * delegate to these; they are declared here so their definition
 * files see a prototype (missing-prototype gate) and so no other
 * translation unit can reach around the dispatcher.
 */
bool fsp_path_exists(const char *path);
bool fsp_is_directory(const char *path);
bool fsp_file_size(const char *path, uint64_t *size_out);
bool fsp_mkdir_recursive(const char *path);
bool fsp_remove_tree(const char *path);
bool fsp_copy_file(const char *from, const char *to);
bool fsp_write_file(const char *path, const void *data, size_t size);
bool fsp_append_file(const char *path, const void *data, size_t size);
bool fsp_list_directory(const char *path, PlatformDirVisitor visitor,
                        void *user);
bool fsp_unlink(const char *path);

/*
 * Whole-file read loop (filesystem_posix.c): reads path through a
 * growing arena window (4 KiB start, doubling, copy on growth, one
 * NUL byte after the payload). The ARENA BELONGS TO THE CALLER:
 * platform.c passes its internal read arena, which is the documented
 * platform_read_file resolution (the frozen platform.h declares no
 * destroy function, so results accumulate there for the harness
 * lifetime; callers copy when they must keep data). Returns 0 on
 * success (*data_out is arena storage, *size_out the payload size),
 * or the errno value (EFBIG when the read bound below is exceeded —
 * a read is never silently truncated).
 */
#define PLATFORM_READ_MAX_BYTES ((size_t)64u * 1024u * 1024u)

int fsp_read_file(const char *path, SC_Arena *arena, char **data_out,
                  size_t *size_out);

/*
 * Compatibility release channel for platform_read_file results: under
 * the internal-arena resolution the call releases NOTHING (results
 * accumulate for the harness lifetime; see platform.c). It exists so
 * consumers coded against a per-result release channel still link.
 */
void platform_internal_read_release(char *data);

uint64_t clk_monotonic_ms(void);
uint64_t clk_epoch_ms(void);
size_t clk_format_utc_stamp(uint64_t epoch_ms, char *buffer,
                            size_t capacity);
const char *clk_getenv(const char *name);
uint64_t clk_process_id(void);

#endif


/*
 * Canonical errno values for compile-time sentinel verification
 * (defined by <errno.h> included by the platform implementation; the
 * exec-errno channel also assumes a little-endian native int — the
 * documented target assumption, review board W4-R2 F7).
 */
#ifdef ERRNO_VALUES_DEFINED
#undef ERRNO_VALUES_DEFINED
#endif
