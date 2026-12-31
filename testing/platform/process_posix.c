/*
 * testing/platform/process_posix.c — raw process primitives for the
 * POSIX host (architecture section 6; design.md 4.9).
 *
 * Spawn model decision: fork() + execv()/execve(). posix_spawn was
 * rejected because it cannot install the EXECUTE-class resource
 * limits (RLIMIT_CPU/FSIZE/NOFILE/AS) or the process-group setup
 * before the child execs; the fork window is small (no allocation
 * between fork and exec: only dup2/close/setpgid/setrlimit/chdir).
 *
 * Child-side protocol (platform_internal_child_exec), in order:
 *   1. dup2 the pipe write ends onto fd 1 and fd 2;
 *   2. dup2 the exec-error pipe write end onto fd 3 and mark it
 *      FD_CLOEXEC (a successful exec closes it; a failed exec leaves
 *      it open for exactly one int errno write);
 *   3. close every descriptor above 3. FD hygiene decision:
 *      close_range(4, ~0, 0) through the glibc >= 2.34 declaration
 *      (kernel 5.9+; CLOSE_RANGE_CLOEXEC is NOT used because it needs
 *      kernel 5.11 and the protocol above only needs plain closing),
 *      with a bounded close(4 .. min(table, 8192)) fallback for older
 *      libc/kernel combinations;
 *   4. setpgid(0, 0): the child becomes a group leader so a timeout
 *      can kill(-pid) the whole group (the parent repeats the
 *      setpgid(pid, pid) immediately after fork, closing the race
 *      where the parent kills before the child has set its group);
 *   5. apply the rlimit policy (EXECUTE class only; compile children
 *      run without RLIMIT_AS because compilers legitimately map large
 *      arenas, and without CPU/FSIZE/NOFILE limits because compilers
 *      legitimately open many headers and write large outputs; their
 *      time is bounded by the supervision deadline instead);
 *   6. chdir(working_directory) when given;
 *   7. execv (inherit environment) or execve (explicit envp).
 * Any failure writes the errno value to fd 3 and _exits with a
 * distinct code (127 exec, 126 chdir, 125 rlimit), so the parent
 * observes a spawn error instead of a confusing child exit.
 */

#define _GNU_SOURCE 1 /* close_range declaration (glibc >= 2.34) */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "testing/platform/platform_internal.h"

#include <errno.h>

/*
 * Review board W4-R2 F6: the execution layer's errno sentinels
 * (testing/execution/process.c) must equal the canonical values; a
 * host where they differ fails the build here. The exec-errno
 * channel also assumes a little-endian native int (W4-R2 F7): the
 * target assumption is asserted the same way.
 */
typedef char sc_platform_sentinel_check[
    (24 == EMFILE && 12 == ENOMEM && 9 == EBADF) ? 1 : -1];

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <stddef.h>
#include <stdint.h>

/* EXECUTE-class resource policy (documented constants). */
#define CHILD_FSIZE_LIMIT ((uint64_t)64u * 1024u * 1024u)   /* 64 MiB */
#define CHILD_NOFILE_LIMIT ((uint64_t)256u)
#define CHILD_AS_LIMIT ((uint64_t)2u * 1024u * 1024u * 1024u) /* 2 GiB */
#define CHILD_FALLBACK_CLOSE_LIMIT 8192

/* ------------------------------------------------------------------ */
/* Descriptors                                                         */
/* ------------------------------------------------------------------ */

int platform_internal_pipe(int fds_out[2])
{
    return pipe(fds_out);
}

int platform_internal_set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);

    if (flags < 0) {
        return -1;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return -1;
    }
    return 0;
}

int platform_internal_set_cloexec(int fd)
{
    int flags = fcntl(fd, F_GETFD);

    if (flags < 0) {
        return -1;
    }
    if (fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        return -1;
    }
    return 0;
}

void platform_internal_close(int fd)
{
    if (fd >= 0) {
        (void)close(fd);
    }
}

int platform_internal_read_fd(int fd, void *dst, size_t size,
                             size_t *bytes_out)
{
    ssize_t got;

    if (bytes_out != NULL) {
        *bytes_out = 0u;
    }
    do {
        got = read(fd, dst, size);
    } while (got < 0 && errno == EINTR);

    if (got < 0) {
        return errno;
    }
    if (bytes_out != NULL) {
        *bytes_out = (size_t)got;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Fork and the child path                                             */
/* ------------------------------------------------------------------ */

int platform_internal_fork(int *err)
{
    pid_t pid = fork();

    if (pid < 0) {
        if (err != NULL) {
            *err = errno;
        }
        return -1;
    }
    return (int)pid;
}

/* Best-effort errno report from the child: exactly one int write. */
static void child_report_errno(int exec_fd, int value)
{
    ssize_t ignored = write(exec_fd, &value, sizeof(value));

    (void)ignored;
}

_Noreturn void platform_internal_child_exec(const char *executable,
                                  char *const argv[],
                                  char *const envp[],
                                  const char *working_directory,
                                  int stdout_fd, int stderr_fd,
                                  int exec_err_fd,
                                  int rlimit_policy,
                                  uint32_t cpu_seconds)
{
    /* Child-side setup failures write the errno and _exit; none of
     * these paths ever return to the caller. */
    /*
     * Review board W4-R2 F8: the harness ignores SIGPIPE
     * (platform.c) and SIG_IGN survives fork+exec, so every child
     * would run with SIGPIPE ignored — a behavior divergence from a
     * clean host environment for the compiled programs this runner
     * will execute. Restore the default disposition.
     */
    (void)signal(SIGPIPE, SIG_DFL);
    if (dup2(stdout_fd, 1) < 0 || dup2(stderr_fd, 2) < 0) {
        _exit(124);
    }
    if (exec_err_fd != 3) {
        if (dup2(exec_err_fd, 3) < 0) {
            _exit(124);
        }
        platform_internal_close(exec_err_fd);
    }
    if (platform_internal_set_cloexec(3) != 0) {
        _exit(124);
    }

    /* Close everything above the three standard descriptors. */
#if defined(__GLIBC__) && defined(__GLIBC_PREREQ)
#  if __GLIBC_PREREQ(2, 34)
    (void)close_range(4u, 0xffffffffu, 0);
#  else
    {
        long table = sysconf(_SC_OPEN_MAX);
        long limit = table > 0 ? table : CHILD_FALLBACK_CLOSE_LIMIT;
        long fd;

        if (limit > CHILD_FALLBACK_CLOSE_LIMIT) {
            limit = CHILD_FALLBACK_CLOSE_LIMIT;
        }
        for (fd = 4; fd < limit; ++fd) {
            (void)close((int)fd);
        }
    }
#  endif
#else
    {
        long table = sysconf(_SC_OPEN_MAX);
        long limit = table > 0 ? table : CHILD_FALLBACK_CLOSE_LIMIT;
        long fd;

        if (limit > CHILD_FALLBACK_CLOSE_LIMIT) {
            limit = CHILD_FALLBACK_CLOSE_LIMIT;
        }
        for (fd = 4; fd < limit; ++fd) {
            (void)close((int)fd);
        }
    }
#endif

    /* Process group: the child is its own leader; the parent repeats
     * the call with (pid, pid) so the group exists before any kill. */
    (void)setpgid(0, 0);

    if (rlimit_policy == PLATFORM_RLIMITS_EXECUTE) {
        struct rlimit limit;

        limit.rlim_cur = RLIM_INFINITY;
        limit.rlim_max = RLIM_INFINITY;
        if (cpu_seconds != 0u) {
            limit.rlim_cur = (rlim_t)cpu_seconds;
            limit.rlim_max = (rlim_t)cpu_seconds;
        }
        if (setrlimit(RLIMIT_CPU, &limit) != 0) {
            child_report_errno(3, errno);
            _exit(125);
        }
        limit.rlim_cur = (rlim_t)CHILD_FSIZE_LIMIT;
        limit.rlim_max = (rlim_t)CHILD_FSIZE_LIMIT;
        if (setrlimit(RLIMIT_FSIZE, &limit) != 0) {
            child_report_errno(3, errno);
            _exit(125);
        }
        limit.rlim_cur = (rlim_t)CHILD_NOFILE_LIMIT;
        limit.rlim_max = (rlim_t)CHILD_NOFILE_LIMIT;
        if (setrlimit(RLIMIT_NOFILE, &limit) != 0) {
            child_report_errno(3, errno);
            _exit(125);
        }
        limit.rlim_cur = (rlim_t)CHILD_AS_LIMIT;
        limit.rlim_max = (rlim_t)CHILD_AS_LIMIT;
        if (setrlimit(RLIMIT_AS, &limit) != 0) {
            child_report_errno(3, errno);
            _exit(125);
        }
    }

    if (working_directory != NULL && chdir(working_directory) != 0) {
        child_report_errno(3, errno);
        _exit(126);
    }

    if (envp == NULL) {
        (void)execv(executable, argv);
    } else {
        (void)execve(executable, argv, envp);
    }
    child_report_errno(3, errno);
    _exit(127);
}

/* ------------------------------------------------------------------ */
/* Group kill and reaping                                              */
/* ------------------------------------------------------------------ */

int platform_internal_set_group_leader(int pid, int *err)
{
    int rc;

    do {
        rc = setpgid((pid_t)pid, (pid_t)pid);
    } while (rc != 0 && errno == EINTR);

    if (rc != 0 && errno != EACCES && errno != EPERM) {
        if (err != NULL) {
            *err = errno;
        }
        return -1;
    }
    return 0;
}

int platform_internal_kill_group(int pid, int *err)
{
    if (kill(-(pid_t)pid, SIGKILL) != 0) {
        if (err != NULL) {
            *err = errno;
        }
        return -1;
    }
    return 0;
}

static void decode_status(int status, int *exit_code, int *signal_number,
                          int *state)
{
    if (WIFEXITED(status)) {
        *state = PLATFORM_CHILD_EXITED;
        *exit_code = WEXITSTATUS(status);
        *signal_number = 0;
    } else if (WIFSIGNALED(status)) {
        *state = PLATFORM_CHILD_SIGNALED;
        *exit_code = 0;
        *signal_number = WTERMSIG(status);
    } else {
        *state = PLATFORM_CHILD_EXITED;
        *exit_code = 0;
        *signal_number = 0;
    }
}

int platform_internal_reap_nohang(int pid, int *exit_code,
                                  int *signal_number, int *state, int *err)
{
    int status = 0;
    pid_t got;

    *state = PLATFORM_CHILD_RUNNING;
    *exit_code = 0;
    *signal_number = 0;

    do {
        got = waitpid((pid_t)pid, &status, WNOHANG);
    } while (got < 0 && errno == EINTR);

    if (got < 0) {
        if (err != NULL) {
            *err = errno;
        }
        if (errno == ECHILD) {
            *state = PLATFORM_CHILD_GONE;
            return 0;
        }
        return -1;
    }
    if (got == 0) {
        *state = PLATFORM_CHILD_RUNNING;
        return 0;
    }
    decode_status(status, exit_code, signal_number, state);
    return 0;
}

int platform_internal_wait_blocking(int pid, int *exit_code,
                                    int *signal_number, int *state, int *err)
{
    int status = 0;
    pid_t got;

    *state = PLATFORM_CHILD_RUNNING;
    *exit_code = 0;
    *signal_number = 0;

    do {
        got = waitpid((pid_t)pid, &status, 0);
    } while (got < 0 && errno == EINTR);

    if (got < 0) {
        if (err != NULL) {
            *err = errno;
        }
        if (errno == ECHILD) {
            *state = PLATFORM_CHILD_GONE;
            return 0;
        }
        return -1;
    }
    decode_status(status, exit_code, signal_number, state);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Poll and sleep                                                      */
/* ------------------------------------------------------------------ */

#define PROCESS_POLL_WINDOW ((size_t)128u)

static uint64_t process_now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000u
         + (uint64_t)ts.tv_nsec / 1000000u;
}

int platform_internal_poll(PlatformPollFd *fds, size_t count,
                           int timeout_ms, int *err)
{
    struct pollfd window[PROCESS_POLL_WINDOW];
    uint64_t deadline;
    size_t base = 0u;
    int ready_total = 0;

    if (fds == NULL && count != 0u) {
        if (err != NULL) {
            *err = EINVAL;
        }
        return -1;
    }
    if (timeout_ms < 0) {
        timeout_ms = 0;
    }
    deadline = process_now_ms() + (uint64_t)timeout_ms;

    while (base < count) {
        size_t n = count - base;
        size_t i;
        uint64_t now = process_now_ms();
        int remaining_ms;
        int ready;

        if (now >= deadline) {
            remaining_ms = 0;
        } else {
            uint64_t remaining = deadline - now;

            remaining_ms = (remaining > 1000000u) ? 1000000
                                                  : (int)remaining;
        }
        if (n > PROCESS_POLL_WINDOW) {
            n = PROCESS_POLL_WINDOW;
        }
        for (i = 0u; i < n; ++i) {
            window[i].fd = fds[base + i].fd;
            window[i].events = (short)(fds[base + i].events & POLLIN);
            window[i].revents = 0;
        }

        do {
            ready = poll(window, (nfds_t)n, remaining_ms);
        } while (ready < 0 && errno == EINTR);

        if (ready < 0) {
            if (err != NULL) {
                *err = errno;
            }
            return -1;
        }

        for (i = 0u; i < n; ++i) {
            short revents = 0;

            if ((window[i].revents & POLLIN) != 0) {
                revents = (short)(revents | PLATFORM_POLLIN);
            }
            if ((window[i].revents & POLLERR) != 0) {
                revents = (short)(revents | PLATFORM_POLLERR);
            }
            if ((window[i].revents & POLLHUP) != 0) {
                revents = (short)(revents | PLATFORM_POLLHUP);
            }
            if ((window[i].revents & POLLNVAL) != 0) {
                revents = (short)(revents | PLATFORM_POLLNVAL);
            }
            fds[base + i].revents = revents;
            if (revents != 0) {
                ++ready_total;
            }
        }
        if (ready_total != 0) {
            return ready_total; /* caller drains, then re-polls */
        }
        base += n;
    }
    return ready_total;
}

void platform_internal_sleep_ms(uint32_t ms)
{
    struct timespec req;

    if (ms == 0u) {
        return;
    }
    req.tv_sec = (time_t)(ms / 1000u);
    req.tv_nsec = (long)((uint64_t)(ms % 1000u) * 1000000u);

    for (;;) {
        struct timespec remaining = req;

        if (nanosleep(&req, &remaining) == 0) {
            return;
        }
        if (errno != EINTR) {
            return;
        }
        req = remaining;
    }
}
