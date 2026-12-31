# Implementation Plan

**Document ID:** PLAN-001
**Version:** 1.6
**Status:** Active
**Applicability:** spaceyC development waves
**Governing standards:** ACS (`C standard.md`), DOC-001 (`doc standards.md`), spaceyC Design Specification v0.5 (`design.md`)

## 1. Purpose

This document records the staged implementation plan for spaceyC. Each wave delivers a set of milestones from the design specification's implementation order, verifies them against the governing standards, and pushes the result to the repository before the wave ends.

A wave ends only when the local gates, the review board, and the remote CI all pass. CI or review findings of any severity block wave completion until fixed.

## 2. Wave 1 scope

Wave 1 delivers the memory, OS, and lexical foundations: milestones M0 and M1 from the design specification, plus the build, CI, and test infrastructure required by the governing standards.

| Item | Deliverable | Acceptance condition |
|---|---|---|
| M0 | `scstd` arena and OS layer | All arena tests pass; allocation audit clean |
| M0 | `scstd` memory, string, hash, buffer, file, and diagnostic modules | Module tests pass; no hidden allocation |
| M1 | Source manager and lexer | Token tests pass; grammar sized token ring |
| INF | Makefile, CI workflow, test harness | Build and test gates pass locally and remotely |
| DOC | `plan.md`, `README.md` update, storage map | Compliant with DOC-001; storage inventory complete |

## 2.1 Wave 2 scope

Wave 2 delivers milestone M2, the streaming preprocessor, plus the build, CLI, and documentation integration required by the governing standards.

| Item | Deliverable | Acceptance condition |
|---|---|---|
| M2 | Preprocessor core (`src/preprocessor.c`) | Directives: include, define, undef, if, ifdef, ifndef, elif, else, endif, error, line, null directive, pragma once; conditional groups skip correctly; spliced directive names and operands work |
| M2 | Macro engine and identifier interner (`src/macro.c`, `src/interner.c`) | Object and function macros, stringize, paste with raw (unexpanded) operands, rescanning suppression, block safe spelling storage |
| M2 | Preprocessing expression evaluator (`src/pp_expr.c`) | C23 conditional inclusion arithmetic: intmax and uintmax typing, all operators through conditional level, unevaluated side suppression |
| M2 | CLI preprocessor modes (`src/compiler.c`) | `-E` with transactional `-o`, `-I`, `-D`, `-U`, `-fsyntax-only` through the preprocessor, honest `--stats` |
| INF | Test registry, Makefile, CI | Preprocessor suites wired; test binaries build with the full strict warning set; CI runs every gate with a pinned runner |
| DOC | `plan.md`, `README.md`, storage map | Compliant with DOC-001; storage inventory complete |

Deferred with this entry (referenced by `src/preprocessor.h`): the predefined macros `__FILE__`, `__LINE__`, `__STDC__`, `__STDC_VERSION__`, and `__STDC_HOSTED__` are not part of wave 2. M2 acceptance is includes, object and function macros, and conditionals (design section 14). The predefined macros enter with the preprocessor completion milestone together with `__FILE__` consumers for `#line`; the `#line` file name argument is validated and recorded now but has no observable consumer until `__FILE__` exists.

Known wave 2 deviations (each diagnosed explicitly, never silent):

1. A function like macro invocation whose `(` would arrive from the source stream after a replacement boundary is diagnosed as unsupported instead of expanded.
2. Predefined macros are absent (see the deferral above).
3. Macro generated include header names are diagnosed as unsupported.
4. `#pragma` forms other than `once` are diagnosed as unsupported.
5. `#elifdef` and `#elifndef` are diagnosed in every group state and their branch is conservatively never taken.
6. `#error` messages join raw unexpanded token spellings.
7. `#pragma once` identity is the resolved path string; the same file reached through different paths is included again.
8. Included file mappings are held for the whole translation unit (the design permits early unmapping; the location and spelling services justify the lifetime).
9. `-E` line structure is derived from beginning of line flags; a line whose first token is macro generated carries no line break.

## 3. Working method

1. Read `C standard.md`, `doc standards.md`, and `design.md` completely before coding. No section may be skipped.
2. Author shared header contracts for all module interfaces before parallel implementation begins.
3. Implement with five concurrent agents, one file set per agent, against the fixed headers.
4. Integrate, build, and run all local gates: unit tests, sanitizers, stack usage report, and the allocation audit.
5. Submit the integrated code to a five-agent review board. Each reviewer reads the governing standards and the code and reports findings classified per the ACS defect taxonomy.
6. Fix every reported finding, however minor, and rerun all gates.
7. Update documentation, commit, and push to `main` at the end of the wave. CI must pass before the wave is considered done.

## 4. Local gates

| Gate | Command | Required result |
|---|---|---|
| Build | `make` | Compiler and test binaries build without diagnostics under `-std=c2x -O2 -Wall -Wextra -Werror` and the full warning set in `Makefile` |
| Unit tests | `make test` | Every `scstd`, lexer, source, and preprocessor suite test passes |
| Sanitizers | `make check` | ASan and UBSan builds pass all tests |
| Stack report | `make stack-report` | Per-function stack usage emitted and reviewed against limits |
| Allocation audit | `scripts/audit_allocations.sh` | No direct `malloc`, `calloc`, `realloc`, `free`, `alloca`, VLA, or stdio use in `scstd/` or `src/` |
| Coverage | `make coverage` | Line coverage for `scstd` and `src` reported; no unexplained empty suite |
| Smoke | `make smoke` | End to end CLI run matches the expected preprocessed output and exit codes, including the `-o` publication rename and a spliced literal through `-E` |
| ctest | `make ctest` | The testing framework binary builds under the strict warning set |
| Framework check | `make ctest-check` | The curated corpus and regressions run green through the real pipeline, plus a bounded fuzz smoke (the commit profile; real fuzz campaigns are local only) |

## 5. Wave boundaries

Wave 1 ends when M0 and M1 pass every gate, the review board reports no open findings, the repository is pushed, and remote CI is green. Wave 1 closed with the full local gate set green and CI green.

Wave 2 (M2, the streaming preprocessor) ends under the same conditions. The wave 2 review board reported 5 blocker, 16 major, and 35 minor findings across five reviewers; every finding was fixed and every regression test added before the gates reran. The board also found three conformance defects after integration (stringize and paste operands were expanded instead of raw, and spliced directive names were compared unjoined); all three were fixed to match C23 and cross checked against GCC.

Wave 3 begins milestone M3, types and the symbol table. Each later wave follows the same method with the next milestones in design specification section 14.

## 5.1 Safety applicability assessment (ACS section 78)

ACS section 78 (added to `C standard.md` during wave 2) imposes a controlling safety regime whenever its applicability test is met. The assessment for this project:

1. Classification: spaceyC is a development stage compiler under staged construction. No release, deployment, production use, or certification context exists. The project makes no safety claim, and none may be implied.
2. Hazard relevance: ACS 78.3 names compiler and toolchain faults as a hazard cause. A compiler used to build software for a safety relevant deployment is a toolchain item whose failure can contribute to downstream harm. The design specification therefore requires (design sections 2, 9) that every optimization and transformation carry a proof obligation before it is trusted, and that unsupported constructs be diagnosed rather than approximated.
3. Current assurance set: wave 2 provides systematic empirical evidence only (plan section 6): exhaustive unit suites, sanitizers, static analysis, the allocation audit, GCC differential probes, and transactional outputs. No formal proof exists yet; no proof is claimed.
4. Disposition: until a safety relevant deployment context is declared, the section 78 obligations that are already satisfied are recorded as follows: configuration control through the version control system with cryptographic commit identities (78.16), change impact recording through the wave record and review board (78.16), and honest disclosure of evidence limits (78.17). The remaining section 78 obligations (Safety Authority appointment, hazard register, independent board, qualification dossier, release gates) become binding prerequisites for the first safety relevant claim and are planned with the formal proof stack wave (design section 9). spaceyC MUST NOT be represented as a qualified or certifiable toolchain for any safety critical use before those obligations are discharged.
5. Optimization precedence: per the section 78 controlling rule, no future optimization wave may trade a correctness or diagnostic obligation for a resource objective; the wave gates already encode this (`-Werror`, the allocation audit, and the review board are not relaxable by performance arguments).


## 5.1.1 Wave 4 scope

Wave 4 delivers milestone M4 (declarators and declarations) and the C23 testing infrastructure per `c23-compiler-testing-architecture.md`. The testing framework is implemented in `testing/` against the frozen contracts in `testing/include/`: ctest CLI, discovery, manifests, compiler adapters, process supervision, scheduler, differential engine, failure store, reduction, reporting, and the fuzz generators. Fuzz campaigns are local only (they are too heavy for CI); CI runs the harness self tests, the curated corpus, and regressions. Checkpoint 1 (M4) is recorded below; the testing infrastructure checkpoints follow in this wave.

| Item | Deliverable | Acceptance condition |
|---|---|---|
| M4 | Declarator engine (`src/declarator.c`) | Pointer/array/function declarators bind in the C23 order; the op stack is watermark-reentrant without host recursion |
| M4 | Declaration parser (`src/parser.c`) | Specifier collection and C23 combination rules, storage classes, typedefs, tag declarations, static_assert basic forms, symbol binding with linkage and redeclaration merging; unsupported constructs diagnosed by milestone |
| INF | Type compatibility (`sc_type_compatible`), symbol merge (`sc_symbol_merge`), pp interner and decl stack accessors | Contract extensions recorded in the headers; suite green |
| TST | Declarator and parser suites (`tests/parser/`) | 111 tests at publication (117 after the review board): binding-order battery, constraint taxonomy, positive and negative declaration forms, recovery, deep nesting |
| DOC | `plan.md`, `storage map.md` | Wave 4 record; storage inventory updated |

## 5.2 Wave 3 record

Wave 3 delivers milestone M3 (types and the symbol table) followed by checkpoint 3, a memory policy pass over the wave 1 and wave 2 storage decisions. Checkpoint 3 made four storage reductions:

1. The source manager's fixed `files[256]` table of `path[4096]` (about 1.0 MiB) was replaced by an arena grown record array and an arena of path copies. Distinct file count and path length are no longer compiler limits; an unopenable path, including one longer than the scstd file layer's PATH_MAX window, fails with `SC_IO_ERROR` at the size probe.
2. The macro engine's 4096 byte spelling ceiling was removed. Paste joins, stringize results, and replacement list literals longer than 4096 bytes now store and expand, bounded only by uint32 offsets and arena failure; every paste and stringize that worked before keeps byte identical results.
3. The preprocessor's fixed `relex_buf[4096]` and `desplice_buf[4096]` windows were eliminated. The ## relex callback consumes the joined slice directly and accepts spellings of any length; deslicing allocates an exact size view from the per line scratch.
4. The `-E` drain path no longer holds path sized windows: the temporary output path window lives only in the finalization helper frame, and the publication rename uses the new `sc_file_rename_cstr` (scstd `sc_file_rename` keeps its two conversion windows but is off the production path).

Resolved deviations: the desplice raw slice fallback (a spelling whose despliced form exceeded 4096 bytes was served raw) is eliminated, as are the spelling length rejection and the source manager count and length limits. One contract was narrowed instead of widened: `sc_pp_spelling` previously promised despliced views valid until `sc_pp_destroy`, which the single reused window never delivered; the contract now grants validity until the next `sc_pp_spelling` call or the next `sc_pp_next` call, whichever comes first (the per directive line scratch reset is the real invalidation event; review board W3C3-R3 F1), and every existing consumer (the `-E` writer, diagnostics, directive operands, and the macro engine spelling callback, which copies the bytes it must keep) already consumed each view immediately.

One deferral is recorded with this checkpoint: the source manager register dedup scan stays O(n) per call over n distinct files (quadratic in total over a translation unit); a path hash is future work and was out of scope here.

The checkpoint 3 review board (five reviewers against the governing standards) reported 4 major and 28 minor findings (duplicates between reviewers counted once); every finding was fixed and the board also found one conformance defect the suite had missed (macro engine copy sites recorded the raw source span length for spliced non identifier tokens, so stored spellings over-read their payloads), which was fixed with a regression test proven to fail against the old code.

Checkpoint 3 followed the section 3 five agent working method against frozen headers and reran all local gates with the new regression tests: strict build, unit suite, sanitizers, stack report, allocation audit, smoke, and coverage. `storage map.md` version 2.0 records the resulting inventory.
## 5.3 Wave 4 checkpoint 1 record (M4)

Checkpoint 1 delivers the declarator operation engine and the translation unit declaration parser. Every C23 acceptance and rejection rule in `src/parser.c` was probed against GCC 14.2 with `-std=c23 -pedantic-errors` during development (duplicate specifiers, specifier combination table, storage class rules, linkage rules, redeclaration compatibility, parameter adjustment, static_assert forms, literal suffix grammar including the `llu`/`lu` orders).

Contract extensions recorded with this checkpoint, each documented in its header: `sc_pp_interner` (the parser borrows the preprocessor-owned interner; a second interner would recycle the process singleton and destroy live preprocessor state), `sc_decl_stack_singleton`/`sc_decl_stack_rewind` (borrow access and the watermark rewind step the banner protocol names), `sc_symbol_merge` (redeclaration merging: a compatible redeclaration adopts the more complete type and accumulates the tentative bit), and `sc_type_compatible` (C23 6.2.7 for the implemented kinds).

Known deviations, each diagnosed explicitly (design 1.4; never silently accepted):

1. Abstract function type declarators in parameter lists (`int (int)`) are diagnosed as unsupported until M5; the explicit pointer form is required. One lookahead token cannot distinguish the form from a grouping paren after an abstract base, and the C23 grammar needs the identifier namespace state M5 will add.
2. Initializers, non-literal array bounds, and static_assert conditions beyond integer and character literals are diagnosed as unsupported until M5 (constant expressions).
3. Function definitions are diagnosed as unsupported until M6; the braced body is skipped at the token level and parsing resumes after it.
4. Variadic prototypes, `constexpr`, `thread_local`, `typeof`, `alignas`, `_BitInt`, decimal floating, `_Atomic`, `_Complex`, `nullptr`, attribute specifiers, and aggregate member lists are recognized and diagnosed by milestone.
5. Multi-character constants and exotic escape forms in the M4 basic literal grammar are diagnosed rather than given implementation-defined values.

## 5.4 Wave 4 checkpoint 2 record (testing infrastructure, first half)

Checkpoint 2 lands the ctest framework's foundation layers against the frozen `testing/include/` contracts: the native platform boundary (`platform.c`, `filesystem_posix.c`, `clock_posix.c`, `process_posix.c`), process supervision with the bounded pool (`execution/`), compiler adapters (`candidate`, `gcc`, `clang`), the manifest and discovery layer with import provenance (`corpus/`), JSONL result and failure stores (`storage/`), the differential engine with the preprocessing normalizer and the oracle/classification rules (`differential/`), and the delta-debugging reducer (`reduction/`). Five harness self-test suites (process, manifest, adapter, differential, reduction) run in the main test binary through the same registry as the compiler suites.

Integration findings fixed during this checkpoint (each found by a local gate, not by inspection): the INI splitter served the value starting at the separator when the key carried trailing blanks (every manifest parse failed; the full key set test caught it); three discovery growth allocations used alignment 1 for pointer-carrying records (UBSan); and a pool self-test shifted a 64-bit tag mask past the width (UBSan).

Deferred to the next checkpoint of this wave (recorded, not silent): the `ctest` CLI, config, registry, scheduler, runner, and reporting layers (`testing/core/`, `testing/reporting/`), the fuzz generators and the curated corpus suites (`testing/fuzz/`, `testing/suites/`), the local fuzz campaign driver (`scripts/run_fuzz.sh`), and the `ctest` Makefile targets. The frozen `testing/include/` contracts for all of them are committed.

## 5.5 Wave 4 checkpoint 3 record (conformance fixes; CI repair)

Checkpoint 3 repairs the checkpoint 2 push and lands the compiler conformance defects the wave 4 fuzz campaign and corpus verification found.

CI repair: the `.gitignore` pattern `core` (core dumps) matched the `testing/core/` directory, so `git add -A` silently skipped it while the committed Makefile referenced `testing/core/test_types.c`; remote CI failed on the missing file. The patterns are root-anchored now (`/core`, `/core.*`) and the file is restored.

Conformance defects fixed, each with a regression test proven to fail against the pre-fix code:

1. `#undef` then a same-name `#define` served the dead record's body (macro table). Root cause: `sc_macro_lookup` and the redefinition check used the map ENTRY index as the record index; `sc_map_insert`'s tombstone-reuse path reassociates an old entry with the new key. The scstd map gained `sc_map_get` (value lookup; `sc_map_find`'s entry index is documented as an internal position), and both consumers read the value.
2. An object-like body containing `##` pushed RAW, emitting the unglued tokens (`int a ## b ;`) where C23 6.10.5.3 pastes in every replacement list. Both expansion sites (frame span and source stream) substitute `##`-bearing object-like bodies through the zero-parameter invocation path; bodies without `##` keep the raw push.
3. Stringize spelling invented spaces between adjacent tokens (`"JOIN ( 7 , 7 )"` for GCC's `"JOIN(7, 7)"`), violating C23 6.10.5.1p4. The lexer now records a `SC_TOKEN_FLAG_HAD_WS` bit per token (whitespace or a comment preceded it; snapshot and resume carry the pending bit), the macro engine's ownership copies preserve it (including the paste relex, which keeps the left operand's context), the stringize walker emits a blank exactly where the source had whitespace, and both substitution branches lead a parameter series with the body position's whitespace context instead of the expansion's own.

The sandbox recycling during this checkpoint lost the pre-review working tree of the ctest core, reporting, and fuzz layers; they are rebuilt in the next checkpoint with the integration fixes already applied at the source (scheduler edge direction, adapter argv NULL sentinel, the tokenizing -E normalizer with digit separators, the summary-state initialization and test-level rate accounting).

## 5.6 Wave 4 checkpoint 4 record (ctest completion; fuzz campaigns)

Checkpoint 4 completes the testing infrastructure and runs the local fuzz campaigns.

Completed layers, rebuilt after the sandbox recycling with every integration fix at the source: the orchestration core (`testing/core/`: helpers, config, registry, scheduler, runner, main), the reporting layer (`testing/reporting/`: summary fold + four renderers), and the fuzz layer (`testing/fuzz/`: the registry with mix64, custom23, rawbytes, emi, and the external csmith/yarpgen adapters with exact setup reasons; the local-only campaign driver `scripts/run_fuzz.sh` and the CI-profile `scripts/ctest_selfcheck.sh`). The curated corpus after the review board: 61 manifests — preprocessing (18 positive incl. the three wave 4 conformance-fix pins, 3 negative), declarations (11 positive, 15 negative incl. 6 tagged spaceyc0 profile rejections: initializers, function definitions, variadic, constexpr, constant-expression bounds, long double), types (6), lexical (4), and 4 regression manifests; every case verified against `spaceyc -fsyntax-only` and GCC 14.2 `-std=c23 -pedantic-errors` (the profile-rejection cases verified as GCC-accepted by design).

Integration fixes baked in at the source (each found by a gate or the campaign; the scheduler, fold, adapter, normalizer, and generator layers are pinned by unit tests, and the runner-level rules are exercised end to end by `make ctest-check`): the scheduler's reverse edges name the dependent (the release test stalls forever against the swapped edge); the adapter version probe's argv NULL sentinel (every adapter reported EFAULT-unavailable without it); the -E normalizer is a pp-token tokenizer (whitespace collapsing flagged the same token sequence; digit separators keep 1'506 one token); the summary fold initializes `entry_capacity_hint` explicitly (a stale value writes through NULL entries — a SEGV only with dirty stack reuse) and counts test-level verdicts for the applicable rate; the runner keeps its CtReport internal (aliasing it to the caller's RunSummary pointer overflowed the caller's stack — the exit-path SEGV); rejection expectations are candidate-scoped; reference compilers run `-pedantic-errors`; the TEST_FUZZ verdict is the fuzz contract (clean or diagnosed exit in 0..2, never a signal — a diagnosed rejection of byte soup is a pass for every compiler) and rawbytes runs without the -E differential (byte soup has no -E oracle).

Campaign findings, both fixed with regression tests: an erroneous token in a `#define` replacement list (unterminated character constant; wave 4 rawbytes seed 14/17) latched the sticky resource fatal and `-E` exited 3 instead of 2 — the directive-body token source now classifies erroneous tokens as diagnosed lexical errors in both the fresh-pull and the lookahead-pushback branches, and the recovery records the real token so the rest of the file is not swallowed; and a zero-length spelling captured into a macro argument took the zero-byte arena request (NULL by contract) as exhaustion and latched the resource fatal — the ownership copy stores the empty spelling.

Campaign results on the ASan/UBSan-instrumented candidate (three seeds, 250 iterations each): custom23 250/250 with 0 crashes and 0 timeouts per seed and every -E differential matching GCC; rawbytes 250/250 per seed (the robustness invariant holds; both findings above were found and fixed this checkpoint); emi 250/250 per seed. csmith and yarpgen are absent from this sandbox; the adapters report the exact setup reasons (set CSMITH / YARPPATH). `make ctest-check` and `scripts/ctest_selfcheck.sh` are the CI profile; `scripts/run_fuzz.sh` drives the real campaigns locally.

## 5.7 Wave 4 review board record

The five-agent review board (five reviewers against the governing standards: `C standard.md`, `doc standards.md`, `c23-compiler-testing-architecture.md`, `design.md`) examined the full wave 4 surface: the compiler changes (reviewer 1: declarator, parser, macro engine wave 4 sites, lexer; 20 findings), the platform/execution/adapter layers (reviewer 2: 19 findings), the orchestration core and differential engine (reviewer 3: 17 findings), the fuzz generators and corpus (reviewer 4: 12 findings, with empirical verification of 943 archived outputs, all 59 then-current corpus sources against both compilers, and a 120-file -E differential sample), and the tests and documentation (reviewer 5: 14 findings with exact capacity arithmetic). Every finding was fixed in four follow-up checkpoints with regression tests; the round-2 verification of reviewer 2's workspace self tests additionally exposed and fixed a real `platform_remove_tree` bug (the natural loop-end rmdir targeted the last unlinked child path instead of the directory).

Probed dispositions recorded during the fixes: GCC 14.2 accepts `const const int` (duplicate qualifiers are legal in C23 mode) and `int f(void x);` (a named void parameter in a declaration), and rejects `int f(); int f(int);` (an empty parameter list IS the void prototype, matching the design's choice); each ruling is encoded in the tests. The `()` prototype flattening and the design's M5/M6/M8 profile rejections stay recorded deviations.

## 6. Verification level disclosure

The wave 2 evidence level is unchanged from the disclosure below: systematic empirical evidence (exhaustive unit suites, sanitizers, static analysis, allocation audit, GCC differential probes for preprocessor semantics) with no claim of formal proof. The Lean obligations remain planned for the proof stack installation wave.

The full ACS formal verification regime (Lean, Isabelle/HOL, cvc5, Z3) is not installed in this environment. Wave 1 therefore provides the strongest locally available assurance per ACS section 72.2 rung 7: exhaustive unit tests, sanitizers, static analysis, and differential checks, recorded as systematic empirical evidence. No claim of formal proof is made for wave 1. Installing the proof stack and discharging the design specification's Lean obligations is planned for a later wave.

## 7. Revision history

| Version | Description |
|---|---|
| 1.0 | Initial publication; wave 1 scope and working method. |
| 1.1 | Wave 2 record: M2 scope, deviations and deferrals, board outcome, gate table updates, and the ACS section 78 safety applicability assessment. |
| 1.2 | Wave 3 record: M3 delivery and checkpoint 3 storage reductions, resolved deviations, the narrowed `sc_pp_spelling` despliced view contract, the dedup scan deferral, and the smoke gate row. |
| 1.3 | Wave 4 scope and checkpoint 1 record: M4 declarator engine and declaration parser, contract extensions, probed conformance basis, and diagnosed deviations. Checkpoint 2 record: the ctest foundation layers, integration findings, and the deferred core, fuzz, and reporting halves. |
| 1.4 | Wave 4 checkpoint 3 record: the .gitignore CI repair and the three fuzz-found conformance fixes (undef/redefine dead body via sc_map_get, object-like ## paste, stringize source spacing per C23 6.10.5.1p4) with regression tests. |
| 1.5 | Wave 4 checkpoint 4 record: the ctest core, reporting, and fuzz layers rebuilt with the integration fixes at the source; the curated corpus; the campaign findings (define-body and captured-argument erroneous tokens misclassified as resource failures) fixed with regression tests; campaign results. |
| 1.6 | Wave 4 review board record: 82 findings across five reviewers, every one fixed with regression tests in four follow-up checkpoints (including a real platform bug the new workspace self tests exposed); the CI profile extended with ctest-check; the corpus at 61 manifests. |
