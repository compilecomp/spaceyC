/*
 * testing/core/main.c — the ctest CLI (architecture section 16).
 *
 * Parses the command line through config_load, dispatches through
 * runner_execute, prints the terminal summary (or the requested
 * report format), and maps the outcome to the architecture's exit
 * codes: 0 all applicable passed, 1 failures (incl. XPASS), 2 usage
 * error, 3 infrastructure failure, 4 unresolved present.
 *
 * All output goes through the platform writers; no stdio anywhere.
 */

#include "testing/core/ct_internal.h"

#include "scstd/memory.h"

#include "testing/include/platform.h"

#include <stddef.h>

int main(int argc, char **argv)
{
    SC_Arena *arena;
    CtConfig config;
    char *usage = NULL;
    int parsed;
    RunSummary summary;
    int code;

    arena = ct_harness_arena();
    if (arena == NULL) {
        (void)platform_write_stderr(
            "ctest: harness arena initialization failed\n", 51u);
        return 3;
    }
    parsed = config_load(argc == 0 ? 0 : argc - 1,
                         argc == 0 ? NULL : argv + 1, &config, &usage,
                         arena);
    if (parsed == 2) {
        if (usage != NULL) {
            (void)platform_write_stderr(usage, ct_cstr_len(usage));
            (void)platform_write_stderr("\n", 1u);
        }
        return 2;
    }
    if (usage != NULL) {
        /* --help: print and stop. */
        (void)platform_write_stdout(usage, ct_cstr_len(usage));
        return 0;
    }

    {
        CtReport report;

        sc_memset(&report, 0, sizeof(report));
        code = runner_execute(&config, &summary, &report);
        if (config.command == CT_COMMAND_RUN ||
            config.command == CT_COMMAND_DIFF ||
            config.command == CT_COMMAND_FUZZ) {
            SC_Buffer out;

            if (sc_buffer_init(&out, arena, 0u) == SC_OK) {
                switch (config.report_format) {
                case CT_REPORT_JSON:
                    render_json(&report, &out);
                    break;
                case CT_REPORT_JUNIT:
                    render_junit(&report, &out);
                    break;
                case CT_REPORT_MARKDOWN:
                    render_markdown(&report, &out);
                    break;
                default:
                    render_terminal(&report, &out);
                    break;
                }
                (void)platform_write_stdout(
                    (const char *)sc_buffer_bytes(&out).data,
                    sc_buffer_bytes(&out).length);
            }
        }
    }
    return code;
}
