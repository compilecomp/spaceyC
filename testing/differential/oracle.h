#ifndef TESTING_DIFFERENTIAL_ORACLE_H
#define TESTING_DIFFERENTIAL_ORACLE_H

#include <stdbool.h>
#include <stddef.h>

#include "scstd/buffer.h"
#include "testing/include/test_types.h"

/*
 * Differential oracle helpers (architecture section 11; wave 4).
 *
 * This small header exists because the frozen public headers declare
 * neither the status resolution nor the failure classifier: ctest.h
 * declares only the diff functions, and test_types.h declares only
 * the enums. The runner (Agent 3) and the self tests include this
 * file; it is self-contained and adds nothing to testing/include.
 *
 * Resolution rules (a mismatch is evidence, never an automatically
 * confirmed defect; a pass of an expected failure stays visible):
 *
 *   decision             xfail        status
 *   ORACLE_MATCH         false        PASS
 *   ORACLE_MATCH         true         XPASS (architecture section 8:
 *                                     a stale expected failure must
 *                                     stay visible; the runner counts
 *                                     it in RunSummary.xpassed)
 *   ORACLE_MISMATCH      false        UNRESOLVED (never auto-FAIL)
 *   ORACLE_MISMATCH      true         XFAIL
 *   ORACLE_INCONCLUSIVE  any          UNRESOLVED
 *   ORACLE_INVALID_TEST  any          INFRA_ERROR
 */

TestStatus oracle_resolve_status(OracleDecision decision, bool xfail);

/*
 * Failure classification (architecture section 13; test_types.h
 * taxonomy). Convention used for phase attribution:
 *
 *   - compiler_exit_code == -1 marks a compile phase that produced no
 *     exit status (signal, timeout, spawn error); the failure belongs
 *     to the compiler.
 *   - compiler_exit_code == 0 on a run-kind test means the compile
 *     succeeded, so a CRASH/TIMEOUT/FAIL belongs to the program
 *     phase (FAIL_RUNTIME).
 *   - For an INFRA_ERROR result, skip_reason text refines the
 *     infrastructure class ("workspace", "manifest", "storage",
 *     "scheduler", "reporting" substrings; anything else is
 *     FAIL_INFRA_PROCESS, the process layer being the default
 *     observer). The runner can always override with precise
 *     knowledge.
 *
 * Returns FAIL_CLASS_NONE for every non-failure status (PASS, SKIP,
 * XFAIL, XPASS, and UNRESOLVED: unresolved evidence is never a
 * classified defect).
 */
FailureClass classify_outcome(const TestResult *result, TestKind kind);

/*
 * -E output normalization (architecture section 11; internal helper,
 * exposed for the differential self tests). Drops GCC/clang
 * preprocessor linemarkers (lines whose first three bytes are '#',
 * ' ', and a digit, e.g. `# 1 "file.c"` and `# 0 "<built-in>"`),
 * then re-lexes the remainder into a CANONICAL TOKEN STREAM (the
 * wave 4 tokenizer): one preprocessing token per line, its exact
 * bytes followed by '\n' (identifiers, pp-numbers with digit
 * separators, prefixed literals with u8, punctuators via
 * longest-match). Two -E outputs represent the same token sequence
 * exactly when their canonical streams are byte equal; whitespace
 * differences and adjacency differences ("( *" vs "(*") compare
 * EQUAL, and genuinely different token sequences stay DIFFERENT
 * ("+ +" vs "++").
 * with no leading or trailing separator, so a missing final newline
 * never fabricates a mismatch. Non-whitespace bytes are compared
 * verbatim downstream.
 *
 * Returns false only when the output buffer cannot grow (arena
 * exhaustion); a NULL input with a nonzero length is invalid and
 * also returns false. A NULL/empty input normalizes to the empty
 * token stream. The folded stream is APPENDED to out (the buffer is
 * never reset, and no separator is inserted between separate calls —
 * compare.c uses one fresh buffer per side).
 */
bool ct_normalize_tokens(const char *in, size_t n, SC_Buffer *out);

#endif
