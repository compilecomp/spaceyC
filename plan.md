# Implementation Plan

**Document ID:** PLAN-001
**Version:** 1.2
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
## 6. Verification level disclosure

The wave 2 evidence level is unchanged from section 6 below: systematic empirical evidence (exhaustive unit suites, sanitizers, static analysis, allocation audit, GCC differential probes for preprocessor semantics) with no claim of formal proof. The Lean obligations remain planned for the proof stack installation wave.

The full ACS formal verification regime (Lean, Isabelle/HOL, cvc5, Z3) is not installed in this environment. Wave 1 therefore provides the strongest locally available assurance per ACS section 72.2 rung 7: exhaustive unit tests, sanitizers, static analysis, and differential checks, recorded as systematic empirical evidence. No claim of formal proof is made for wave 1. Installing the proof stack and discharging the design specification's Lean obligations is planned for a later wave.

## 7. Revision history

| Version | Description |
|---|---|
| 1.0 | Initial publication; wave 1 scope and working method. |
| 1.1 | Wave 2 record: M2 scope, deviations and deferrals, board outcome, gate table updates, and the ACS section 78 safety applicability assessment. |
| 1.2 | Wave 3 record: M3 delivery and checkpoint 3 storage reductions, resolved deviations, the narrowed `sc_pp_spelling` despliced view contract, the dedup scan deferral, and the smoke gate row. |
