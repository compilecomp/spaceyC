/*
 * testing/fuzz/yarpgen_adapter.c — external adapter for YARPGen
 * (c23-compiler-testing-architecture.md sections 12, 20; wave 4,
 * task W4-T2).
 *
 * Resolution order (first hit wins, probed with access(X_OK)):
 *   1. environment YARPPATH — used verbatim when it contains a '/',
 *      otherwise searched on PATH;
 *   2. PATH search for the bare name "yarpgen".
 *
 * Availability is confirmed by a bounded --version probe through
 * process_spawn (5 s; explicit argv, no shell). When the tool is
 * absent the adapter reports available = false with the setup reason
 * naming the environment variable:
 *
 *   "yarpgen unavailable: set YARPPATH to the yarpgen executable
 *    (or put yarpgen on PATH); build from
 *    https://github.com/intel/yarpgen"
 *
 * Sandbox note (wave 4): yarpgen is not installed here (`which
 * csmith yarpgen` finds nothing), so the unavailable path is the one
 * the self tests exercise; the reason string above is the exact text
 * they assert on (searching for "YARP").
 *
 * generate(seed, output_path): YARPGen writes its generated program
 * to a .c file in the CURRENT WORKING DIRECTORY (no -o flag), so the
 * adapter
 *   1. creates the directory holding output_path,
 *   2. spawns <yarpgen> --seed <decimal-seed> with that directory as
 *      working_directory (30 s bound),
 *   3. finds the lexicographically smallest *.c entry that is not
 *      output_path itself (YARPGen names its files with an internal
 *      counter; taking the smallest name is deterministic for a
 *      fresh directory, which is what the campaign gives it),
 *   4. copies that file's bytes to output_path.
 * Any spawn error, timeout, signal, nonzero exit, or missing product
 * means no program was produced: generate returns false (generator
 * failure class), never a test verdict.
 *
 * DETERMINISM NOTE: an external tool owns its own stream; the adapter
 * contributes ONLY (executable, argv, working directory, timeout) and
 * records them, per the architecture's provenance rules.
 * Repeatability relies on the tool's --seed contract.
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

static size_t yr_cstr_len(const char *s)
{
    size_t len = 0u;

    while (s[len] != '\0') {
        ++len;
    }
    return len;
}

static bool yr_copy_bounded(char *dst, size_t cap, const char *src)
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

static bool yr_has_slash(const char *s)
{
    size_t i;

    for (i = 0u; s[i] != '\0'; ++i) {
        if (s[i] == '/') {
            return true;
        }
    }
    return false;
}

static size_t yr_render_u64(uint64_t value, char *buffer, size_t cap)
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

/* strcmp semantics (unsigned bytes), both NUL terminated. */
static int yr_compare(const char *a, const char *b)
{
    size_t i = 0u;

    while (a[i] != '\0' && a[i] == b[i]) {
        ++i;
    }
    return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
}

static bool yr_ends_with_dot_c(const char *name)
{
    size_t len = yr_cstr_len(name);

    return len >= 2u && name[len - 2u] == '.' && name[len - 1u] == 'c';
}

/* PATH search (POSIX empty segment = current directory). */
static bool yr_resolve_on_path(const char *name, char *out, size_t cap)
{
    const char *path = platform_getenv("PATH");
    size_t name_len = yr_cstr_len(name);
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

/* Directory part of path ('.' when none); also returns the basename
 * through base_out/base_cap. */
static bool yr_split_path(const char *path, char *dir, size_t dir_cap,
                          const char **base_out)
{
    size_t len = yr_cstr_len(path);
    size_t last_slash = 0u;
    size_t i;
    bool have_slash = false;

    for (i = 0u; i < len; ++i) {
        if (path[i] == '/') {
            last_slash = i;
            have_slash = true;
        }
    }
    if (!have_slash) {
        if (!yr_copy_bounded(dir, dir_cap, ".")) {
            return false;
        }
        *base_out = path;
        return true;
    }
    if (last_slash + 1u >= dir_cap) {
        return false;
    }
    for (i = 0u; i < last_slash; ++i) {
        dir[i] = path[i];
    }
    dir[i] = '\0';
    if (i == 0u) {
        dir[0] = '/';
        dir[1] = '\0';
    }
    *base_out = &path[last_slash + 1u];
    return true;
}

/* ------------------------------------------------------------------ */
/* Adapter state (single instance; see generator.c)                    */
/* ------------------------------------------------------------------ */

#define YR_EXE_CAP 4096u
#define YR_VERSION_CAP 256u
#define YR_REASON_CAP 512u
#define YR_NAME_CAP 256u

typedef struct {
    bool probed;
    bool available;
    char executable[YR_EXE_CAP];
    char version[YR_VERSION_CAP];
    char reason[YR_REASON_CAP];
} YarpgenState;

static YarpgenState yarpgen_state;

/* ------------------------------------------------------------------ */
/* Resolution and probes                                               */
/* ------------------------------------------------------------------ */

static void yr_take_first_line(const char *data, size_t size)
{
    size_t i = 0u;

    if (data == NULL) {
        return;
    }
    while (i + 1u < sizeof(yarpgen_state.version) &&
           i < size && data[i] != '\n' && data[i] != '\0') {
        yarpgen_state.version[i] = data[i];
        ++i;
    }
    yarpgen_state.version[i] = '\0';
}

static bool yr_probe_version(const char *executable)
{
    char arg0[YR_EXE_CAP];
    char arg_version[] = "--version";
    char *argv[3];
    ProcessSpec spec;
    ProcessOutput out;
    bool ok;

    if (!yr_copy_bounded(arg0, sizeof(arg0), executable)) {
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
            yr_take_first_line(out.stdout_data, out.stdout_size);
        } else {
            yr_take_first_line(out.stderr_data, out.stderr_size);
        }
    }
    process_output_destroy(&out);
    return ok;
}

static const char yarpgen_reason_body[] =
    "yarpgen unavailable: set YARPPATH to the yarpgen executable "
    "(or put yarpgen on PATH); build from "
    "https://github.com/intel/yarpgen";

static void yarpgen_resolve(void)
{
    const char *env = NULL;

    if (yarpgen_state.probed) {
        return;
    }
    yarpgen_state.probed = true;
    yarpgen_state.available = false;
    (void)yr_copy_bounded(yarpgen_state.reason, YR_REASON_CAP,
                          yarpgen_reason_body);

    env = platform_getenv("YARPPATH");
    if (env != NULL && env[0] != '\0') {
        if (yr_has_slash(env)) {
            if (yr_copy_bounded(yarpgen_state.executable, YR_EXE_CAP,
                                env) &&
                platform_internal_executable_errno(
                    yarpgen_state.executable) == 0) {
                yarpgen_state.available =
                    yr_probe_version(yarpgen_state.executable);
            }
        } else if (yr_resolve_on_path(env, yarpgen_state.executable,
                                      YR_EXE_CAP)) {
            yarpgen_state.available =
                yr_probe_version(yarpgen_state.executable);
        }
        return;
    }
    if (yr_resolve_on_path("yarpgen", yarpgen_state.executable,
                           YR_EXE_CAP)) {
        yarpgen_state.available =
            yr_probe_version(yarpgen_state.executable);
    }
}

/* ------------------------------------------------------------------ */
/* Product discovery (smallest *.c that is not the output file)        */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *exclude;      /* output basename */
    char best[YR_NAME_CAP];
    bool found;
} YrProductScan;

static bool yr_product_visitor(const char *name, bool is_dir, void *user)
{
    YrProductScan *scan = (YrProductScan *)user;

    if (is_dir || !yr_ends_with_dot_c(name)) {
        return true;
    }
    if (yr_compare(name, scan->exclude) == 0) {
        return true;
    }
    if (!scan->found || yr_compare(name, scan->best) < 0) {
        if (!yr_copy_bounded(scan->best, sizeof(scan->best), name)) {
            return true; /* too long to be a yarpgen product name */
        }
        scan->found = true;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* GeneratorOps                                                        */
/* ------------------------------------------------------------------ */

static const char yarpgen_version_string[] = "yarpgen adapter 1.0 "
                                             "(external; spaceyC wave 4)";

static bool yarpgen_initialize(Generator *generator)
{
    (void)generator;
    yarpgen_resolve();
    return yarpgen_state.available;
}

static bool yarpgen_generate(Generator *generator, uint64_t seed,
                             const char *output_path)
{
    char dir[YR_EXE_CAP];
    const char *base = NULL;
    char arg0[YR_EXE_CAP];
    char arg_seed_flag[] = "--seed";
    char arg_seed[24];
    char *argv[4];
    ProcessSpec spec;
    ProcessOutput out;
    YrProductScan scan;
    char product[YR_EXE_CAP];
    char *data = NULL;
    size_t size = 0u;
    bool ok;

    (void)generator;
    if (output_path == NULL) {
        return false;
    }
    yarpgen_resolve();
    if (!yarpgen_state.available ||
        !yr_split_path(output_path, dir, sizeof(dir), &base) ||
        !platform_mkdir_recursive(dir) ||
        yr_render_u64(seed, arg_seed, sizeof(arg_seed)) == 0u ||
        !yr_copy_bounded(arg0, sizeof(arg0),
                         yarpgen_state.executable)) {
        return false;
    }
    argv[0] = arg0;
    argv[1] = arg_seed_flag;
    argv[2] = arg_seed;
    argv[3] = NULL;
    spec.executable = yarpgen_state.executable;
    spec.argv = argv;
    spec.envp = NULL;
    spec.working_directory = dir;
    spec.timeout_ms = 30000u; /* bounded campaign contract */
    spec.max_stdout_bytes = 1024u * 1024u;
    spec.max_stderr_bytes = 1024u * 1024u;
    out = process_spawn(&spec);
    ok = out.termination == PROCESS_EXITED && out.exit_code == 0;
    process_output_destroy(&out);
    if (!ok) {
        return false;
    }

    /* Find the generated program: smallest *.c in the working
     * directory, never the output file itself. */
    scan.exclude = base;
    scan.found = false;
    scan.best[0] = '\0';
    if (!platform_list_directory(dir, yr_product_visitor, &scan) ||
        !scan.found) {
        return false;
    }
    if (!yr_copy_bounded(product, sizeof(product), dir) ||
        yr_cstr_len(product) + 1u +
                yr_cstr_len(scan.best) + 1u >
            sizeof(product)) {
        return false;
    }
    product[yr_cstr_len(product)] = '/';
    if (!yr_copy_bounded(&product[yr_cstr_len(product)],
                         sizeof(product) - yr_cstr_len(product),
                         scan.best)) {
        return false;
    }
    if (!platform_read_file(product, &data, &size)) {
        return false;
    }
    ok = size != 0u &&
         platform_write_file(output_path, data, size);
    return ok;
}

static void yarpgen_shutdown(Generator *generator)
{
    (void)generator; /* static state; nothing to release */
}

/* Declared extern in testing/fuzz/generator.c (registry surface);
 * local prototypes satisfy -Wmissing-prototypes here. */
GeneratorInfo yarpgen_generator_info(void);

const GeneratorOps yarpgen_generator_ops = {
    "yarpgen",
    yarpgen_version_string,
    yarpgen_initialize,
    yarpgen_generate,
    yarpgen_shutdown,
    NULL
};

GeneratorInfo yarpgen_generator_info(void)
{
    GeneratorInfo info;

    yarpgen_resolve();
    info.name = "yarpgen";
    info.available = yarpgen_state.available;
    info.unavailable_reason = yarpgen_state.available
                                  ? NULL
                                  : yarpgen_state.reason;
    return info;
}
