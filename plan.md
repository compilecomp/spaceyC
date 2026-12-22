# Implementation Plan

**Document ID:** PLAN-001
**Version:** 1.0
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
| M1 | Source manager and lexer | Token tests pass; grammar-sized token ring |
| INF | Makefile, CI workflow, test harness | Build and test gates pass locally and remotely |
| DOC | `plan.md`, `README.md` update, storage map | Compliant with DOC-001; storage inventory complete |

## 3. Working method

1. Read `C standard.md`, `doc standards.md`, and `design.md` completely before coding. No section may be skipped.
2. Author shared header contracts for all module interfaces before parallel implementation begins.
3. Implement with five concurrent agents, one file set per agent, against the fixed headers.
4. Integrate, build, and run all local gates: unit tests, sanitizers, stack-usage report, and the allocation audit.
5. Submit the integrated code to a five-agent review board. Each reviewer reads the governing standards and the code and reports findings classified per the ACS defect taxonomy.
6. Fix every reported finding, however minor, and rerun all gates.
7. Update documentation, commit, and push to `main` at the end of the wave. CI must pass before the wave is considered done.

## 4. Local gates

| Gate | Command | Required result |
|---|---|---|
| Build | `make` | Compiler and test binaries build without diagnostics under `-std=c2x -O2 -Wall -Wextra -Werror` |
| Unit tests | `make test` | Every `scstd` and lexer test passes |
| Sanitizers | `make check` | ASan and UBSan builds pass all tests |
| Stack report | `make stack-report` | Per-function stack usage emitted and reviewed against limits |
| Allocation audit | `scripts/audit_allocations.sh` | No direct `malloc`, `calloc`, `realloc`, `free`, `alloca`, VLA, or stdio use in `scstd/` or `src/` |
| Coverage | `make coverage` | Line coverage for `scstd` and `src` reported; no unexplained empty suite |

## 5. Wave boundaries

Wave 1 ends when M0 and M1 pass every gate, the review board reports no open findings, the repository is pushed, and remote CI is green.

Wave 2 begins milestone M2, the streaming preprocessor. Each later wave follows the same method with the next milestones in design specification section 14.

## 6. Verification level disclosure

The full ACS formal-verification regime (Lean, Isabelle/HOL, cvc5, Z3) is not installed in this environment. Wave 1 therefore provides the strongest locally available assurance per ACS section 72.2 rung 7: exhaustive unit tests, sanitizers, static analysis, and differential checks, recorded as systematic empirical evidence. No claim of formal proof is made for wave 1. Installing the proof stack and discharging the design specification's Lean obligations is planned for a later wave.

## 7. Revision history

| Version | Description |
|---|---|
| 1.0 | Initial publication; wave 1 scope and working method. |
