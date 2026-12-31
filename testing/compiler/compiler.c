/*
 * testing/compiler/compiler.c — the adapter dispatcher and the shared
 * compile driver (architecture section 5).
 *
 * CompileResult ownership: compiler.h has no arena parameter, so each
 * compile call owns ONE per-call arena (the capture ownership
 * protocol, capture.h). The driver COPIES the process stdout/stderr
 * into that arena as two owned stream buffers (a StreamHeader before
 * each, live count 2); compiler_result_destroy releases both, and the
 * second release destroys the per-call arena. The PROCESS arena is
 * released earlier, by process_output_destroy, inside this driver.
 *
 * Timeout policy: every compile is bounded. The default is 30 s;
 * CTEST_COMPILE_TIMEOUT_MS overrides it (clamped to [1000, 600000]).
 * The version probe uses a fixed 2 s bound. A compile failure, crash,
 * or timeout is ALWAYS a CompileResult: the harness never terminates
 * on a compiler outcome.
 */

#include "testing/compiler/compiler_internal.h"
#include "testing/compiler/flags.h"
#include "testing/execution/capture.h"
#include "testing/include/platform.h"
#include "testing/platform/platform_internal.h"
#include "testing/include/process.h"

#include <stddef.h>
#include <stdint.h>

#define COMPILE_DEFAULT_TIMEOUT_MS ((uint64_t)30000u)
#define COMPILE_MIN_TIMEOUT_MS ((uint64_t)1000u)
#define COMPILE_MAX_TIMEOUT_MS ((uint64_t)600000u)
#define VERSION_PROBE_TIMEOUT_MS ((uint64_t)2000u)
#define COMPILE_MAX_CAPTURE ((size_t)1024u * 1024u)
#define VERSION_MAX_CAPTURE ((size_t)8192u)

/* ------------------------------------------------------------------ */
/* Local helpers                                                       */
/* ------------------------------------------------------------------ */

static size_t cc_cstr_len(const char *s)
{
    size_t len = 0u;

    if (s == NULL) {
        return 0u;
    }
    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

/* Bounded copy; false when it does not fit. */
static bool cc_copy_bounded(char *dst, size_t capacity, const char *src)
{
    size_t len = cc_cstr_len(src);

    if (len + 1u > capacity) {
        return false;
    }
    for (size_t i = 0u; i < len; ++i) {
        dst[i] = src[i];
    }
    dst[len] = '\0';
    return true;
}

/* Manual decimal parse of the timeout override; false on garbage. */
static bool cc_parse_timeout(const char *text, uint64_t *out)
{
    uint64_t value = 0u;

    if (text == NULL || text[0] == '\0') {
        return false;
    }
    for (size_t i = 0u; text[i] != '\0'; ++i) {
        if (text[i] < '0' || text[i] > '9') {
            return false;
        }
        if (value > (UINT64_MAX - (uint64_t)(text[i] - '0')) / 10u) {
            return false;
        }
        value = value * 10u + (uint64_t)(text[i] - '0');
    }
    *out = value;
    return true;
}

static uint64_t compile_timeout_ms(void)
{
    uint64_t value = 0u;

    if (cc_parse_timeout(platform_getenv("CTEST_COMPILE_TIMEOUT_MS"),
                         &value)) {
        if (value < COMPILE_MIN_TIMEOUT_MS) {
            return COMPILE_MIN_TIMEOUT_MS;
        }
        if (value > COMPILE_MAX_TIMEOUT_MS) {
            return COMPILE_MAX_TIMEOUT_MS;
        }
        return value;
    }
    return COMPILE_DEFAULT_TIMEOUT_MS;
}

FlagProfile adapter_flag_profile(CompilerKind kind)
{
    return (kind == COMPILER_CANDIDATE) ? FLAGS_CANDIDATE
           : (kind == COMPILER_GCC) ? FLAGS_GCC
                                    : FLAGS_CLANG;
}

/* ------------------------------------------------------------------ */
/* Version probe                                                       */
/* ------------------------------------------------------------------ */

/*
 * Runs <exe> --version with a 2 s bound and records the first line.
 * Availability decision (documented):
 *   - PROCESS_SPAWN_ERROR: available = false, reason carries the
 *     access() errno for a precise message;
 *   - PROCESS_TIMED_OUT: available = false (a --version that hangs
 *     cannot back compile jobs);
 *   - PROCESS_SIGNALED: available = false;
 *   - otherwise available = true and the version is the first line of
 *     stdout, or of stderr when stdout is empty (some drivers print
 *     the banner on stderr), truncated to the field size.
 */
static void adapter_probe(AdapterImpl *impl)
{
    char flag_version[] = "--version";
    char *argv[3];
    ProcessSpec spec;
    ProcessOutput out;
    size_t size = 0u;

    argv[0] = impl->executable;
    argv[1] = flag_version;
    argv[2] = NULL; /* argv is NULL terminated (process.h contract);
                       the missing sentinel made every probe exec
                       fail with EFAULT and every adapter report
                       unavailable (wave 4 integration finding). */

    spec.executable = impl->executable;
    spec.argv = argv;
    spec.envp = NULL;
    spec.working_directory = NULL;
    spec.timeout_ms = VERSION_PROBE_TIMEOUT_MS;
    spec.max_stdout_bytes = VERSION_MAX_CAPTURE;
    spec.max_stderr_bytes = VERSION_MAX_CAPTURE;

    out = process_spawn(&spec);

    if (out.termination == PROCESS_SPAWN_ERROR) {
        int err = out.spawn_error;
        size_t used = 0u;
        char digits[12];
        size_t count = 0u;

        if (err == 0) {
            err = platform_internal_executable_errno(impl->executable);
        }
        if (err == 0) {
            err = 2; /* ENOENT: no better evidence available */
        }
        impl->available = false;
        used = (size_t)0u;
        if (!cc_copy_bounded(impl->unavailable_reason,
                             sizeof(impl->unavailable_reason),
                             "executable '")) {
            impl->unavailable_reason[0] = '\0';
            process_output_destroy(&out);
            return;
        }
        used = cc_cstr_len(impl->unavailable_reason);
        for (size_t i = 0u;
             impl->executable[i] != '\0' &&
             used + 1u < sizeof(impl->unavailable_reason);
             ++i) {
            impl->unavailable_reason[used++] = impl->executable[i];
        }
        if (used + 1u < sizeof(impl->unavailable_reason)) {
            impl->unavailable_reason[used++] = '\'';
        }
        if (used + 1u < sizeof(impl->unavailable_reason)) {
            impl->unavailable_reason[used++] = ' ';
        }
        do {
            digits[count++] = (char)('0' + (char)(err % 10));
            err /= 10;
        } while (err != 0 && count < sizeof(digits));
        while (count != 0u &&
               used + 1u < sizeof(impl->unavailable_reason)) {
            impl->unavailable_reason[used++] = digits[--count];
        }
        impl->unavailable_reason[used] = '\0';
        process_output_destroy(&out);
        return;
    }
    if (out.termination == PROCESS_TIMED_OUT) {
        impl->available = false;
        (void)cc_copy_bounded(impl->unavailable_reason,
                              sizeof(impl->unavailable_reason),
                              "version probe timed out");
        process_output_destroy(&out);
        return;
    }
    if (out.termination == PROCESS_SIGNALED) {
        impl->available = false;
        (void)cc_copy_bounded(impl->unavailable_reason,
                              sizeof(impl->unavailable_reason),
                              "version probe terminated by a signal");
        process_output_destroy(&out);
        return;
    }

    impl->available = true;
    impl->unavailable_reason[0] = '\0';

    {
        const char *line = out.stdout_data;
        size_t length = out.stdout_size;

        if (line == NULL || length == 0u) {
            line = out.stderr_data;
            length = out.stderr_size;
        }
        size = (length < sizeof(impl->version) - 1u)
                   ? length
                   : sizeof(impl->version) - 1u;
        for (size_t i = 0u; i < size; ++i) {
            if (line[i] == '\n') {
                size = i;
                break;
            }
            impl->version[i] = line[i];
        }
        impl->version[size] = '\0';
    }
    process_output_destroy(&out);
}

/* ------------------------------------------------------------------ */
/* Executable resolution                                               */
/* ------------------------------------------------------------------ */

/*
 * compiler.h: each adapter "resolves its executable from the
 * configured override or the PATH default". The process layer execs
 * with execv semantics (no PATH search), so the ADAPTER owns PATH
 * resolution: a spelling containing '/' is used verbatim (relative
 * spellings resolve against the harness working directory, exactly
 * like the Makefile targets); a bare name is searched on PATH
 * (empty segments mean the current directory, POSIX convention)
 * through the platform's access(X_OK) probe. The resolved absolute
 * spelling is recorded in CompilerInfo.executable_path.
 */
static bool cc_has_slash(const char *s)
{
    for (size_t i = 0u; s[i] != '\0'; ++i) {
        if (s[i] == '/') {
            return true;
        }
    }
    return false;
}

/*
 * Searches PATH for an executable `name`; writes the first
 * X_OK-qualified spelling into out and returns true. False when PATH
 * is absent or nothing qualifies.
 */
static bool cc_resolve_on_path(const char *name, char *out,
                               size_t capacity)
{
    const char *path = platform_getenv("PATH");
    size_t name_len = cc_cstr_len(name);
    size_t i = 0u;

    if (path == NULL || name_len == 0u || capacity == 0u) {
        return false;
    }
    for (;;) {
        size_t seg_start = i;
        size_t seg_len;
        const char *prefix;
        size_t prefix_len;

        while (path[i] != '\0' && path[i] != ':') {
            ++i;
        }
        seg_len = i - seg_start;
        if (seg_len == 0u) {
            prefix = "./"; /* empty PATH segment: current directory */
            prefix_len = 2u;
        } else {
            prefix = &path[seg_start];
            prefix_len = seg_len;
        }
        if (prefix_len + 1u + name_len + 1u <= capacity) {
            size_t used = 0u;

            for (size_t j = 0u; j < prefix_len; ++j) {
                out[used++] = prefix[j];
            }
            out[used++] = '/';
            for (size_t j = 0u; j < name_len; ++j) {
                out[used++] = name[j];
            }
            out[used] = '\0';
            if (platform_internal_executable_errno(out) == 0) {
                return true;
            }
        }
        if (path[i] == '\0') {
            break;
        }
        ++i; /* skip the separator */
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Construction                                                        */
/* ------------------------------------------------------------------ */

/*
 * Builds the unavailable reason "executable '<name>' not found on
 * PATH" into the bounded field.
 */
static void cc_reason_not_on_path(char *reason, size_t capacity,
                                  const char *name)
{
    static const char head[] = "executable '";
    static const char tail[] = "' not found on PATH";
    size_t used = 0u;

    for (size_t i = 0u; head[i] != '\0' && used + 1u < capacity; ++i) {
        reason[used++] = head[i];
    }
    for (size_t i = 0u;
         name[i] != '\0' && used + 1u < capacity; ++i) {
        reason[used++] = name[i];
    }
    for (size_t i = 0u; tail[i] != '\0' && used + 1u < capacity; ++i) {
        reason[used++] = tail[i];
    }
    reason[used] = '\0';
}

static Compiler *adapter_construct(const CompilerOps *ops,
                                   CompilerKind kind, const char *name,
                                   const char *executable)
{
    Compiler *compiler;
    AdapterImpl *impl;
    char resolved[4096];

    if (ops == NULL || name == NULL || executable == NULL) {
        return NULL;
    }
    compiler = (Compiler *)platform_internal_map(sizeof(Compiler) +
                                                 sizeof(AdapterImpl));
    if (compiler == NULL) {
        return NULL;
    }
    compiler->ops = ops;
    compiler->implementation = (void *)((char *)(void *)compiler +
                                        sizeof(Compiler));

    impl = (AdapterImpl *)compiler->implementation;
    impl->kind = kind;
    impl->available = false;
    impl->unavailable_reason[0] = '\0';
    impl->version[0] = '\0';
    if (!cc_copy_bounded(impl->name, sizeof(impl->name), name)) {
        platform_internal_unmap(compiler,
                                sizeof(Compiler) + sizeof(AdapterImpl));
        return NULL;
    }

    /* The configured spelling is always recorded first (info shows
     * what was configured even when resolution fails). */
    if (!cc_copy_bounded(impl->executable, sizeof(impl->executable),
                         executable)) {
        platform_internal_unmap(compiler,
                                sizeof(Compiler) + sizeof(AdapterImpl));
        return NULL;
    }

    if (cc_has_slash(executable)) {
        /* Verbatim (absolute or harness-CWD relative) spelling. */
        adapter_probe(impl);
        return compiler;
    }

    /* Bare name: resolve on PATH (adapter-owned resolution; the
     * process layer execs without a PATH search). */
    if (!cc_resolve_on_path(executable, resolved, sizeof(resolved))) {
        /* Construction never fails for a missing compiler: report
         * unavailable with the precise reason, no doomed probe. */
        cc_reason_not_on_path(impl->unavailable_reason,
                              sizeof(impl->unavailable_reason),
                              executable);
        return compiler;
    }
    if (!cc_copy_bounded(impl->executable, sizeof(impl->executable),
                         resolved)) {
        platform_internal_unmap(compiler,
                                sizeof(Compiler) + sizeof(AdapterImpl));
        return NULL;
    }

    adapter_probe(impl);
    return compiler;
}

Compiler *adapter_create(const CompilerOps *ops, CompilerKind kind,
                         const char *name, const char *env_var,
                         const char *default_exe)
{
    const char *override = platform_getenv(env_var);
    const char *executable = default_exe;

    if (override != NULL && override[0] != '\0') {
        executable = override; /* used verbatim, env-resolved by execv */
    }
    return adapter_construct(ops, kind, name, executable);
}

Compiler *adapter_create_with_exe(const CompilerOps *ops,
                                  CompilerKind kind, const char *name,
                                  const char *executable)
{
    return adapter_construct(ops, kind, name, executable);
}

void adapter_destroy_driver(Compiler *self)
{
    if (self == NULL) {
        return;
    }
    platform_internal_unmap(self,
                            sizeof(Compiler) + sizeof(AdapterImpl));
}

CompilerInfo adapter_get_info_driver(Compiler *self)
{
    CompilerInfo info;
    AdapterImpl *impl =
        (self != NULL) ? (AdapterImpl *)self->implementation : NULL;

    info.name = (impl != NULL) ? impl->name : NULL;
    info.executable_path = (impl != NULL && impl->available)
                               ? impl->executable
                               : ((impl != NULL) ? impl->executable
                                                 : NULL);
    info.version_string = (impl != NULL) ? impl->version : NULL;
    info.kind = (impl != NULL) ? impl->kind : COMPILER_CANDIDATE;
    info.available = (impl != NULL) ? impl->available : false;
    info.unavailable_reason = (impl != NULL && !impl->available)
                                  ? impl->unavailable_reason
                                  : NULL;
    return info;
}

/* ------------------------------------------------------------------ */
/* Compile driver                                                      */
/* ------------------------------------------------------------------ */

static CompileResult compile_unavailable_result(void)
{
    CompileResult result;

    result.success = false;
    result.exit_code = -1; /* no process ran: no exit status exists */
    result.stdout_data = NULL;
    result.stdout_size = 0u;
    result.stderr_data = NULL;
    result.stderr_size = 0u;
    result.duration_ms = 0u;
    result.timed_out = false;
    result.crashed = false;
    result.output_truncated = false;
    result.spawn_error = 0; /* launched-field sentinel: 0 = no spawn
                             * attempt failed (the extension's round-2
                             * fix: the constructor is the init point
                             * for every result path, and an
                             * indeterminate value here classified
                             * every clean compile as infrastructure) */
    return result;
}

CompileResult adapter_compile_driver(Compiler *self,
                                     const CompileRequest *request)
{
    AdapterImpl *impl;
    FlagVector vector;
    ProcessSpec spec;
    ProcessOutput out;
    CompileResult result;
    CaptureOwner *owner;

    result = compile_unavailable_result();
    if (self == NULL || self->implementation == NULL ||
        request == NULL || request->source_path == NULL) {
        return result;
    }
    impl = (AdapterImpl *)self->implementation;
    if (!impl->available) {
        return result;
    }

    owner = capture_owner_create();
    if (owner == NULL) {
        return result;
    }

    flags_build(&vector, owner, adapter_flag_profile(impl->kind),
                impl->executable, request);
    if (vector.argv == NULL) {
        capture_owner_destroy(owner);
        return result;
    }

    spec.executable = impl->executable;
    spec.argv = vector.argv;
    spec.envp = NULL;      /* inherit the harness environment */
    spec.working_directory = NULL; /* paths are harness-CWD relative */
    spec.timeout_ms = request->timeout_ms != 0u
                         ? request->timeout_ms
                         : compile_timeout_ms();
    spec.max_stdout_bytes = COMPILE_MAX_CAPTURE;
    spec.max_stderr_bytes = COMPILE_MAX_CAPTURE;

    out = process_spawn(&spec);

    /* Copy both streams into the per-call arena (owned protocol). */
    result.stdout_data = capture_owned_copy(owner, out.stdout_data,
                                            out.stdout_size);
    result.stderr_data = capture_owned_copy(owner, out.stderr_data,
                                            out.stderr_size);
    if (result.stdout_data == NULL || result.stderr_data == NULL) {
        if (result.stdout_data == NULL && result.stderr_data == NULL) {
            capture_owner_destroy(owner);
        } else {
            capture_owned_destroy(result.stdout_data);
            capture_owned_destroy(result.stderr_data);
        }
        process_output_destroy(&out);
        return compile_unavailable_result();
    }
    result.stdout_size = out.stdout_size;
    result.stderr_size = out.stderr_size;
    result.output_truncated = out.output_truncated;
    result.duration_ms = out.duration_ms;

    switch (out.termination) {
    case PROCESS_EXITED:
        result.exit_code = out.exit_code;
        result.success = (out.exit_code == 0);
        break;
    case PROCESS_SIGNALED:
        result.exit_code = -1;
        result.crashed = true;
        result.success = false;
        break;
    case PROCESS_TIMED_OUT:
        result.exit_code = -1;
        result.timed_out = true;
        result.success = false;
        break;
    case PROCESS_SPAWN_ERROR:
        /* Review board W4-R2 F14: the spawn errno rides on the
         * result so the runner classifies a vanished executable as
         * infrastructure, never as a compiler outcome. */
        result.exit_code = -1;
        result.success = false;
        result.spawn_error = out.spawn_error != 0 ? out.spawn_error : 2;
        break;
    default:
        result.exit_code = -1;
        result.success = false;
        break;
    }

    process_output_destroy(&out); /* releases the PROCESS arena */
    return result; /* the per-call arena rides inside the result */
}

/* ------------------------------------------------------------------ */
/* Public dispatch (compiler.h)                                        */
/* ------------------------------------------------------------------ */

CompileResult compiler_compile(Compiler *compiler,
                               const CompileRequest *request)
{
    if (compiler == NULL || compiler->ops == NULL ||
        compiler->ops->compile == NULL) {
        return compile_unavailable_result();
    }
    return compiler->ops->compile(compiler, request);
}

CompilerInfo compiler_get_info(Compiler *compiler)
{
    if (compiler == NULL || compiler->ops == NULL ||
        compiler->ops->get_info == NULL) {
        CompilerInfo info;

        info.name = NULL;
        info.executable_path = NULL;
        info.version_string = NULL;
        info.kind = COMPILER_CANDIDATE;
        info.available = false;
        info.unavailable_reason = NULL;
        return info;
    }
    return compiler->ops->get_info(compiler);
}

void compiler_destroy(Compiler *compiler)
{
    if (compiler == NULL || compiler->ops == NULL ||
        compiler->ops->destroy == NULL) {
        return;
    }
    compiler->ops->destroy(compiler);
}

void compiler_result_destroy(CompileResult *result)
{
    if (result == NULL) {
        return;
    }
    /* Two owned streams of the per-call arena: the second release
     * destroys the arena (capture.h protocol). */
    capture_owned_destroy(result->stdout_data);
    capture_owned_destroy(result->stderr_data);
    result->stdout_data = NULL;
    result->stderr_data = NULL;
    result->stdout_size = 0u;
    result->stderr_size = 0u;
}

size_t compiler_describe_argv(Compiler *compiler,
                              const CompileRequest *request,
                              char *buffer, size_t capacity)
{
    AdapterImpl *impl;
    FlagVector vector;
    CaptureOwner *owner;
    size_t needed;

    if (compiler == NULL || compiler->implementation == NULL ||
        request == NULL) {
        if (buffer != NULL && capacity != 0u) {
            buffer[0] = '\0';
        }
        return 1u;
    }
    impl = (AdapterImpl *)compiler->implementation;

    owner = capture_owner_create();
    if (owner == NULL) {
        if (buffer != NULL && capacity != 0u) {
            buffer[0] = '\0';
        }
        return 1u;
    }
    flags_build(&vector, owner, adapter_flag_profile(impl->kind),
                impl->executable, request);
    needed = flags_render(&vector, buffer, capacity);
    capture_owner_destroy(owner);
    return needed;
}
