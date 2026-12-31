/*
 * testing/compiler/flags.c — argv construction for the three adapters
 * (architecture section 5). The policy table is documented in
 * flags.h; this file only assembles arrays and copies bytes. No shell
 * string exists anywhere in this translation unit.
 */

#include "testing/compiler/flags.h"

#include "scstd/memory.h"

#include <stddef.h>

#define FLAGS_STAGE_MAX ((size_t)64u)
#define FLAGS_EXTRAS_MAX ((size_t)40u)

/* Local bounded length (no <string.h>: -Iscstd shadows it). */
static size_t flags_cstr_len(const char *s)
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

/* Copies a string into the arena (bounded by FLAGS_STRING_MAX). */
static char *flags_dup(CaptureOwner *owner, const char *text)
{
    size_t len = flags_cstr_len(text);
    char *copy;

    if (len == 0u) {
        return NULL;
    }
    if (len + 1u > 4096u) {
        return NULL; /* bounded: no plausible compiler flag is longer */
    }
    copy = (char *)capture_owner_alloc(owner, len + 1u, (size_t)1u);
    if (copy == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < len; ++i) {
        copy[i] = text[i];
    }
    copy[len] = '\0';
    return copy;
}

/* Builds "-<prefix><suffix>" in the arena. */
static char *flags_join(CaptureOwner *owner, const char *prefix,
                        const char *suffix)
{
    size_t plen = flags_cstr_len(prefix);
    size_t slen = flags_cstr_len(suffix);
    char *joined;

    if (plen == 0u || slen == 0u || plen + slen + 1u > 4096u) {
        return NULL;
    }
    joined = (char *)capture_owner_alloc(owner, plen + slen + 1u,
                                         (size_t)1u);
    if (joined == NULL) {
        return NULL;
    }
    for (size_t i = 0u; i < plen; ++i) {
        joined[i] = prefix[i];
    }
    for (size_t i = 0u; i < slen; ++i) {
        joined[plen + i] = suffix[i];
    }
    joined[plen + slen] = '\0';
    return joined;
}

static const char *flags_level_name(OptimizationLevel level)
{
    switch (level) {
    case OPT_O0:
        return "0";
    case OPT_O1:
        return "1";
    case OPT_O2:
        return "2";
    case OPT_O3:
        return "3";
    case OPT_OS:
        return "s";
    default:
        return "2"; /* out-of-range requests compile at the gcc default */
    }
}

/*
 * Stage-based builder: pointers collect in a fixed window, then the
 * exact argv array is allocated once. Extras beyond the bound are
 * dropped (documented; the runner passes none today).
 */
void flags_build(FlagVector *vector, CaptureOwner *owner,
                 FlagProfile profile, const char *executable,
                 const CompileRequest *request)
{
    char *stage[FLAGS_STAGE_MAX];
    size_t count = 0u;

    vector->argv = NULL;
    vector->argc = 0u;
    if (owner == NULL || executable == NULL || request == NULL ||
        request->source_path == NULL) {
        return;
    }

    {
        char *exe = flags_dup(owner, executable);

        if (exe == NULL) {
            return;
        }
        stage[count++] = exe;
    }

    if (profile != FLAGS_CANDIDATE) {
        const char *mode = (request->standard_mode != NULL &&
                            request->standard_mode[0] != '\0')
                               ? request->standard_mode
                               : "c23";
        char *std_flag = flags_join(owner, "-std=", mode);
        char *opt_flag = flags_join(owner, "-O",
                                    flags_level_name(
                                        request->optimization));

        if (std_flag == NULL || opt_flag == NULL) {
            return;
        }
        /*
         * Version requirement (review board W4-R2 F15): GCC accepts
         * the `c23` spelling only from GCC 14 (older releases use
         * `c2x`); Clang accepts c23 from Clang 18. The probed
         * version string is recorded in CompilerInfo but does not
         * gate the flag; on an older host every reference compile
         * fails at the argv level and surfaces as ordinary compile
         * failures. The harness documents the requirement here
         * instead of silently falling back (a silent c2x fallback
         * would change the tested language mode).
         */
        stage[count++] = std_flag;
        stage[count++] = opt_flag;
        if (count < FLAGS_STAGE_MAX) {
            char *no_color = flags_dup(owner, "-fno-diagnostics-color");

            if (no_color == NULL) {
                return;
            }
            stage[count++] = no_color;
        }
        /*
         * Strict conformance mode for the reference compilers: the
         * conformance corpus records C23 constraint violations that
         * GCC accepts as EXTENSIONS or pedantic warnings by default
         * (a forward enum reference, a lone # in an object-like
         * macro, a macro redefined with a different body all pass
         * plain -std=c23). -pedantic-errors makes the reference
         * reject exactly what the standard rejects, so reference
         * agreement is meaningful evidence (wave 4 corpus run: 6
         * reference jobs failed on cases GCC only warned about).
         */
        if (count < FLAGS_STAGE_MAX) {
            char *pedantic = flags_dup(owner, "-pedantic-errors");

            if (pedantic == NULL) {
                return;
            }
            stage[count++] = pedantic;
        }
        if (request->warnings_as_errors && count < FLAGS_STAGE_MAX) {
            char *werror = flags_dup(owner, "-Werror");

            if (werror == NULL) {
                return;
            }
            stage[count++] = werror;
        }
    }

    for (size_t i = 0u; i < request->extra_count; ++i) {
        char *extra;

        if (count >= FLAGS_STAGE_MAX - 4u ||
            i >= FLAGS_EXTRAS_MAX ||
            request->extra_args == NULL ||
            request->extra_args[i] == NULL) {
            break; /* bounded extras; documented drop policy */
        }
        extra = flags_dup(owner, request->extra_args[i]);
        if (extra == NULL) {
            return;
        }
        stage[count++] = extra;
    }

    /* Mode tail. */
    if (request->preprocess_only) {
        char *flag_e = flags_dup(owner, "-E");

        if (flag_e == NULL) {
            return;
        }
        stage[count++] = flag_e;
        if (request->output_path != NULL && count + 1u < FLAGS_STAGE_MAX) {
            char *flag_o = flags_dup(owner, "-o");
            char *output = flags_dup(owner, request->output_path);

            if (flag_o == NULL || output == NULL) {
                return;
            }
            stage[count++] = flag_o;
            stage[count++] = output;
        }
    } else if (request->output_path != NULL) {
        if (profile == FLAGS_CANDIDATE) {
            /*
             * Object emission is an M6+ milestone, so the destination
             * is dropped — but the MODE still applies: the candidate
             * runs -fsyntax-only (compiler.h: output_path is ignored
             * in syntax mode, never the mode itself). The runner
             * reports the object-request skip with its own reason.
             */
            char *flag_syntax = flags_dup(owner, "-fsyntax-only");

            if (flag_syntax == NULL) {
                return;
            }
            stage[count++] = flag_syntax;
        } else {
            char *flag_c = flags_dup(owner, "-c");
            char *flag_o = flags_dup(owner, "-o");
            char *output = flags_dup(owner, request->output_path);

            if (flag_c == NULL || flag_o == NULL || output == NULL) {
                return;
            }
            if (count + 2u < FLAGS_STAGE_MAX) {
                stage[count++] = flag_c;
                stage[count++] = flag_o;
                stage[count++] = output;
            }
        }
    } else {
        char *flag_syntax = flags_dup(owner, "-fsyntax-only");

        if (flag_syntax == NULL) {
            return;
        }
        stage[count++] = flag_syntax;
    }

    {
        char *source = flags_dup(owner, request->source_path);

        if (source == NULL) {
            return;
        }
        stage[count++] = source;
    }

    vector->argv = (char **)capture_owner_alloc(
        owner, (count + 1u) * sizeof(char *), (size_t)16u);
    if (vector->argv == NULL) {
        return;
    }
    for (size_t i = 0u; i < count; ++i) {
        vector->argv[i] = stage[i];
    }
    vector->argv[count] = NULL;
    vector->argc = count;
}

size_t flags_render(const FlagVector *vector, char *buffer,
                    size_t capacity)
{
    size_t needed = 1u; /* terminator */

    if (vector == NULL || vector->argv == NULL) {
        if (capacity != 0u && buffer != NULL) {
            buffer[0] = '\0';
        }
        return 1u;
    }
    for (size_t i = 0u; i < vector->argc; ++i) {
        needed += flags_cstr_len(vector->argv[i]) + 1u; /* arg + '\n' */
    }
    if (buffer == NULL || capacity == 0u) {
        return needed;
    }

    {
        size_t used = 0u;

        for (size_t i = 0u; i < vector->argc; ++i) {
            const char *arg = vector->argv[i];
            size_t len = flags_cstr_len(arg);

            for (size_t j = 0u; j < len && used + 1u < capacity; ++j) {
                buffer[used++] = arg[j];
            }
            if (used + 1u < capacity) {
                buffer[used++] = '\n';
            }
        }
        buffer[used] = '\0';
    }
    return needed;
}
