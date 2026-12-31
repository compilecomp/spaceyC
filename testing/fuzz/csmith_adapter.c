/*
 * testing/fuzz/csmith_adapter.c — external adapter for Csmith
 * (c23-compiler-testing-architecture.md sections 12, 20; wave 4,
 * task W4-T2).
 *
 * Resolution order (first hit wins, probed with access(X_OK)):
 *   1. environment CSMITH — used verbatim when it contains a '/',
 *      otherwise searched on PATH;
 *   2. environment CSMITH_HOME — "<CSMITH_HOME>/bin/csmith";
 *   3. PATH search for the bare name "csmith".
 *
 * Availability is confirmed by a bounded --version probe through
 * process_spawn (5 s; no shell, explicit argv). When the tool is
 * absent the adapter reports available = false with the setup reason
 * naming the environment variable, so the campaign layer prints a
 * SKIP instead of silently passing:
 *
 *   "csmith unavailable: set CSMITH to the csmith executable (or set
 *    CSMITH_HOME so $CSMITH_HOME/bin/csmith exists, or put csmith on
 *    PATH); build from https://github.com/csmith-project/csmith"
 *
 * Sandbox note (wave 4): neither csmith nor yarpgen is installed here
 * (`which csmith yarpgen` finds nothing), so the unavailable path is
 * the one exercised by the self tests; the reason string above is the
 * exact text they assert on (searching for "CSMITH").
 *
 * generate(seed, output_path) runs
 *     <csmith> --seed <decimal-seed>
 * with a 30 s bound and captures stdout (Csmith writes the generated
 * program to stdout); the captured bytes are written to output_path
 * through platform_write_file. Any spawn error, timeout, signal, or
 * nonzero exit means no program was produced: generate returns false
 * (generator failure class), never a test verdict.
 *
 * DETERMINISM NOTE: an external tool owns its own stream; the adapter
 * contributes ONLY (executable, argv, timeout) and records them, per
 * the architecture's provenance rules. Repeatability relies on the
 * tool's --seed contract.
 *
 * No heap, no stdio, no OS headers beyond the platform boundary
 * (platform_internal.h is the documented X_OK probe channel used by
 * testing/compiler/compiler.c). <string.h> is not included; byte
 * helpers are local.
 */

#include "testing/include/generator.h"
#include "testing/include/platform.h"
#include "testing/include/process.h"
#include "testing/platform/platform_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Local byte helpers                                                  */
/* ------------------------------------------------------------------ */

static size_t cs_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool cs_copy_bounded(char *dst, size_t cap, const char *src)
{
    size_t i = 0u;

    while (src[i] != '\0') {
        if (i + 1u >= cap) {
            return false;
        }
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
    return true;
}

static bool cs_has_slash(const char *s)
{
    size_t i;

    for (i = 0u; s[i] != '\0'; ++i) {
        if (s[i] == '/') {
            return true;
        }
    }
    return false;
}

static size_t cs_render_u64(uint64_t value, char *buffer, size_t cap)
{
    char tmp[20];
    size_t digits = 0u;
    size_t out = 0u;

    do {
        tmp[digits++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    if (digits >= cap) {
        return 0u;
    }
    while (digits != 0u) {
        buffer[out++] = tmp[--digits];
    }
    buffer[out] = '\0';
    return out;
}

/* Appends src to dst (used < cap); returns false when it would not
 * fit. */
static bool cs_append_bounded(char *dst, size_t cap, const char *src)
{
    size_t used = cs_cstr_len(dst);
    size_t i;

    for (i = 0u; src[i] != '\0'; ++i) {
        if (used + 1u >= cap) {
            return false;
        }
        dst[used++] = src[i];
    }
    dst[used] = '\0';
    return true;
}

/* PATH search (POSIX empty segment = current directory). Writes the
 * first X_OK spelling into out. */
static bool cs_resolve_on_path(const char *name, char *out, size_t cap)
{
    const char *path = platform_getenv("PATH");
    size_t name_len = cs_cstr_len(name);
    size_t i = 0u;

    if (path == NULL || name_len == 0u || cap == 0u) {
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
            prefix = "./";
            prefix_len = 2u;
        } else {
            prefix = &path[seg_start];
            prefix_len = seg_len;
        }
        if (prefix_len + 1u + name_len + 1u <= cap) {
            size_t used = 0u;
            size_t j;

            for (j = 0u; j < prefix_len; ++j) {
                out[used++] = prefix[j];
            }
            out[used++] = '/';
            for (j = 0u; j < name_len; ++j) {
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
        ++i;
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Adapter state (single instance; see generator.c)                    */
/* ------------------------------------------------------------------ */

#define CS_EXE_CAP 4096u
#define CS_VERSION_CAP 256u
#define CS_REASON_CAP 512u

typedef struct {
    bool probed;
    bool available;
    char executable[CS_EXE_CAP];
    char version[CS_VERSION_CAP];
    char reason[CS_REASON_CAP];
} CsmithState;

static CsmithState csmith_state;

/* ------------------------------------------------------------------ */
/* Resolution and probes                                               */
/* ------------------------------------------------------------------ */

/* First line of captured output (stdout preferred, stderr fallback),
 * NUL terminated into state.version. */
static void cs_take_first_line(const char *data, size_t size)
{
    size_t i = 0u;

    if (data == NULL) {
        return;
    }
    while (i + 1u < sizeof(csmith_state.version) &&
           i < size && data[i] != '\n' && data[i] != '\0') {
        csmith_state.version[i] = data[i];
        ++i;
    }
    csmith_state.version[i] = '\0';
}

/*
 * Bounded --version probe: explicit argv, no shell. Any clean exit
 * counts as available (tools exit 0 for --version; a diagnostic exit
 * still proves the executable runs).
 */
static bool cs_probe_version(const char *executable)
{
    char arg0[CS_EXE_CAP];
    char arg_version[] = "--version";
    char *argv[3];
    ProcessSpec spec;
    ProcessOutput out;
    bool ok;

    if (!cs_copy_bounded(arg0, sizeof(arg0), executable)) {
        return false;
    }
    argv[0] = arg0;
    argv[1] = arg_version;
    argv[2] = NULL;
    spec.executable = executable;
    spec.argv = argv;
    spec.envp = NULL;
    spec.working_directory = NULL;
    spec.timeout_ms = 5000u;
    spec.max_stdout_bytes = 64u * 1024u;
    spec.max_stderr_bytes = 64u * 1024u;
    out = process_spawn(&spec);
    ok = out.termination == PROCESS_EXITED;
    if (ok) {
        if (out.stdout_size != 0u) {
            cs_take_first_line(out.stdout_data, out.stdout_size);
        } else {
            cs_take_first_line(out.stderr_data, out.stderr_size);
        }
    }
    process_output_destroy(&out);
    return ok;
}

static const char csmith_reason_body[] =
    "csmith unavailable: set CSMITH to the csmith executable (or set "
    "CSMITH_HOME so $CSMITH_HOME/bin/csmith exists, or put csmith on "
    "PATH); build from https://github.com/csmith-project/csmith";

/*
 * Resolves once and caches: executable spelling, version first line,
 * and the unavailable reason. Resolution itself never fails the
 * adapter construction; availability is a fact, not an error.
 */
static void csmith_resolve(void)
{
    const char *env = NULL;

    if (csmith_state.probed) {
        return;
    }
    csmith_state.probed = true;
    csmith_state.available = false;
    (void)cs_copy_bounded(csmith_state.reason, CS_REASON_CAP,
                          csmith_reason_body);

    env = platform_getenv("CSMITH");
    if (env != NULL && env[0] != '\0') {
        if (cs_has_slash(env)) {
            if (cs_copy_bounded(csmith_state.executable, CS_EXE_CAP,
                                env) &&
                platform_internal_executable_errno(
                    csmith_state.executable) == 0) {
                csmith_state.available =
                    cs_probe_version(csmith_state.executable);
            }
        } else if (cs_resolve_on_path(env, csmith_state.executable,
                                      CS_EXE_CAP)) {
            csmith_state.available =
                cs_probe_version(csmith_state.executable);
        }
        if (!csmith_state.available) {
            return;
        }
        return;
    }
    env = platform_getenv("CSMITH_HOME");
    if (env != NULL && env[0] != '\0') {
        char joined[CS_EXE_CAP];

        if (cs_copy_bounded(joined, sizeof(joined), env) &&
            cs_append_bounded(joined, sizeof(joined), "/bin/csmith") &&
            cs_copy_bounded(csmith_state.executable, CS_EXE_CAP,
                            joined) &&
            platform_internal_executable_errno(
                csmith_state.executable) == 0) {
            csmith_state.available =
                cs_probe_version(csmith_state.executable);
        }
        return;
    }
    if (cs_resolve_on_path("csmith", csmith_state.executable,
                           CS_EXE_CAP)) {
        csmith_state.available =
            cs_probe_version(csmith_state.executable);
    }
}

/* ------------------------------------------------------------------ */
/* GeneratorOps                                                        */
/* ------------------------------------------------------------------ */

static const char csmith_version_string[] = "csmith adapter 1.0 "
                                            "(external; spaceyC wave 4)";

static bool csmith_initialize(Generator *generator)
{
    (void)generator;
    csmith_resolve();
    return csmith_state.available;
}

static bool csmith_generate(Generator *generator, uint64_t seed,
                            const char *output_path)
{
    char arg0[CS_EXE_CAP];
    char arg_seed_flag[] = "--seed";
    char arg_seed[24];
    char *argv[4];
    ProcessSpec spec;
    ProcessOutput out;
    bool ok;

    (void)generator;
    if (output_path == NULL) {
        return false;
    }
    csmith_resolve();
    if (!csmith_state.available ||
        cs_render_u64(seed, arg_seed, sizeof(arg_seed)) == 0u ||
        !cs_copy_bounded(arg0, sizeof(arg0),
                         csmith_state.executable)) {
        return false;
    }
    argv[0] = arg0;
    argv[1] = arg_seed_flag;
    argv[2] = arg_seed;
    argv[3] = NULL;
    spec.executable = csmith_state.executable;
    spec.argv = argv;
    spec.envp = NULL;
    spec.working_directory = NULL;
    spec.timeout_ms = 30000u; /* bounded campaign contract */
    spec.max_stdout_bytes = 4u * 1024u * 1024u;
    spec.max_stderr_bytes = 1024u * 1024u;
    out = process_spawn(&spec);
    ok = out.termination == PROCESS_EXITED && out.exit_code == 0 &&
         out.stdout_size != 0u;
    if (ok) {
        ok = platform_write_file(output_path, out.stdout_data,
                                 out.stdout_size);
    }
    process_output_destroy(&out);
    return ok;
}

static void csmith_shutdown(Generator *generator)
{
    (void)generator; /* static state; nothing to release */
}

/* Declared extern in testing/fuzz/generator.c (registry surface);
 * local prototypes satisfy -Wmissing-prototypes here. */
GeneratorInfo csmith_generator_info(void);

const GeneratorOps csmith_generator_ops = {
    "csmith",
    csmith_version_string,
    csmith_initialize,
    csmith_generate,
    csmith_shutdown,
    NULL
};

GeneratorInfo csmith_generator_info(void)
{
    GeneratorInfo info;

    csmith_resolve();
    info.name = "csmith";
    info.available = csmith_state.available;
    info.unavailable_reason = csmith_state.available
                                  ? NULL
                                  : csmith_state.reason;
    return info;
}
