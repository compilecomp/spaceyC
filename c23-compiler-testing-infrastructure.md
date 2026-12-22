# C23 Compiler Testing Infrastructure

## 1. Goals

Build a multi-layer validation platform for a C compiler targeting **C23**. The platform should test the compiler against GCC and Clang/LLVM, but it must not treat either reference compiler as the definition of correctness.

The normative target is **ISO/IEC 9899:2024 (C23)**, including applicable corrigenda and relevant defect-report resolutions. Record the exact standard edition and interpretation used by each test run.

The infrastructure should answer five questions:

1. Does the compiler accept valid C23 programs?
2. Does it correctly diagnose programs that violate C23 constraints?
3. Does generated code preserve the required semantics?
4. Does the compiler interoperate with the target ABI, runtime and C library?
5. Do compiler changes introduce regressions?

These are distinct properties. Keep their test results and pass criteria separate.

## 2. High-level architecture

```text
                  C23 COMPILER TESTING PLATFORM
                              |
                 +------------+------------+
                 |                         |
           TEST CORPORA              TEST GENERATORS
                 |                         |
       +---------+---------+       +-------+--------+
       |         |         |       |       |        |
    C23 spec  Regression  Runtime  Csmith  YARPGen  Reify
    tests     suites      tests    EMI     Quest    Other
       |         |         |       |       |        |
       +---------+---------+-------+-------+--------+
                              |
                       CORPUS ADAPTERS
                              |
                       TEST CLASSIFIER
                              |
                       CENTRAL RUNNER
                              |
              +---------------+---------------+
              |               |               |
          YOUR COMPILER      GCC            CLANG
              |               |               |
              +---------------+---------------+
                              |
                       EXECUTION ENGINE
                              |
                 +------------+------------+
                 |            |            |
              Compile       Execute      Diagnose
                 |            |            |
                 +------------+------------+
                              |
                       RESULT CLASSIFIER
                              |
                 +------------+------------+
                 |            |            |
              Regression   Bug Triage    Artifacts
               Database    + Reducer     + Reports
```

The main components are:

- **Corpus adapters:** import tests from different projects while preserving their original metadata and expectations.
- **Test classifier:** identifies the test's purpose, C language mode, expected outcome, target requirements and applicable oracle.
- **Compiler adapters:** translate a common compiler configuration into compiler-specific command lines.
- **Central runner:** schedules compilation and execution jobs and captures all results.
- **Execution engine:** runs test programs in an isolated environment with time and resource limits.
- **Result classifier:** distinguishes conformance failures, compiler crashes, miscompilations, environmental failures and inconclusive comparisons.
- **Regression database:** stores every test and every confirmed compiler bug permanently.
- **Artifact store:** retains source files, compiler versions, command lines, logs, binaries and minimized reproducers.

Keep this infrastructure in its own repository or as a clearly separated top-level project within the compiler repository. Its interfaces should not depend on compiler implementation details.

## 3. Testing layers

### Layer 1: C23 conformance

This is the standards-validation layer and should have the highest priority.

For each language feature, aim to include:

- Valid programs that must compile.
- Invalid programs that violate a constraint and should be diagnosed.
- Runtime tests for observable semantics.
- Boundary and corner cases.
- Tests for interactions between language features.
- Preprocessor and standard-library coverage where applicable.

Organize tests by standard topic or clause, for example:

```text
c23/
  preprocessing/
  declarations/
  types/
  expressions/
  statements/
  initialization/
  storage-duration/
  attributes/
  atomics/
  library/
  diagnostics/
```

Attach a feature identifier and, where practical, a reference to the relevant standard clause or defect report. Do not rely on directory names alone to establish normative coverage.

### Layer 2: Differential compiler testing

Compile the same eligible test with:

- Your compiler.
- GCC.
- Clang (the C frontend in the LLVM toolchain).

Compare observable behavior for programs whose behavior is defined under the selected implementation and target configuration.

GCC and Clang are **reference implementations**, not infallible oracles. A disagreement is a triage signal, not proof that one particular compiler is wrong.

### Layer 3: Randomized and metamorphic testing

Use generated programs and semantics-preserving transformations to discover bugs that hand-written tests miss.

This layer should include:

- Random program generation.
- Optimization-focused generation.
- Metamorphic transformations.
- Cross-optimization comparisons within your compiler.
- Cross-compiler comparisons where the program's behavior is suitable for comparison.

### Layer 4: ABI and runtime integration

Test the boundaries between generated code and the platform:

- Function argument and return-value passing.
- Struct and union layout and passing.
- Variadic functions.
- Stack and register conventions.
- Calling-convention attributes where supported.
- Compiler builtins and runtime support.
- libc interoperability.
- Startup, linking and object-file compatibility.

Use the ABI specification and runtime contracts as the oracle, not just agreement with another compiler.

### Layer 5: Regression and stress testing

Every confirmed compiler bug should produce a small permanent regression test.

Run the accumulated regression corpus across relevant compiler revisions, optimization levels and supported targets. Keep stress tests separate from fast presubmit tests so that a long-running test does not block routine development unnecessarily.

## 4. Integrating the supplied test suites

The listed projects do not all test the same property. Give each one a defined role and an adapter rather than combining them under a single pass/fail rule.

| Suite or project | Primary role in this infrastructure | Suggested priority | Important caveat |
|---|---|---:|---|
| [Csmith](https://github.com/csmith-project/csmith) | Randomized C generation for differential testing | Very high | Generated cases must be checked for the generator's supported language subset and defined-behavior assumptions. It is not a complete C23 feature suite. |
| [GCC testsuite](https://github.com/gcc-mirror/gcc/tree/master/gcc/testsuite) | Frontend, diagnostics, optimizer, target and regression tests | High | Many tests are GCC-specific, target-specific or use GNU extensions. Select and classify tests rather than importing everything unchanged. |
| [stdtests](https://github.com/winspool/stdtests) | Standard-language and library test material | High | Verify the exact C23 coverage and each test's assumptions before treating it as a conformance oracle. |
| [c-testsuite](https://github.com/c-testsuite/c-testsuite) | Small portable C test programs and regression cases | High | Its existing language tags and expectations may not cover C23; add your own C23 metadata. |
| [glibc tests](https://sourceware.org/git/?p=glibc.git) | libc and platform runtime integration | Medium | Requires a compatible target, sysroot, build setup and runtime environment. Keep it outside the core frontend conformance lane. |
| [LLVM test-suite](https://github.com/llvm/llvm-test-suite) | Whole-program compile, run and performance workloads | Medium | Treat performance measurements separately from correctness and conformance results. |
| [Clang tests](https://github.com/llvm/llvm-project/tree/main/clang/test) | C frontend, parser, semantic analysis and diagnostics | High | Many tests rely on LLVM lit/FileCheck conventions and Clang-specific behavior. Preserve or translate expectations deliberately. |
| [NIST Juliet Test Suite 1.3](https://samate.nist.gov/SARD/test-suites/112) | Security-related code, warnings and instrumentation robustness | Low for conformance; medium for robustness | It is not a C23 conformance suite. Some examples deliberately contain weaknesses, so ordinary output differential testing is generally not a suitable oracle. |
| Quest | Specialized calling-convention and ABI testing | High if its scope matches your target | Confirm the exact project/version and supported ABI before integrating it. Keep ABI results distinct from language-conformance results. |
| Orange3 | Specialized generated-program or arithmetic-optimization testing | Medium, subject to validation | Verify the precise repository, generator assumptions and current maintenance status before making it a required CI dependency. |
| Reify | Semantics-aware program generation/testing | High for supported features | Record the supported type and operation subset. Do not infer full C23 coverage from its use of semantic generation. |
| EMI Compiler Validation Project / Orion | Metamorphic testing, including equivalence-modulo-input transformations | High | The input set and transformation assumptions are part of the test's validity. Preserve them with every generated variant. |
| [YARPGen](https://github.com/intel/yarpgen) | Randomized optimization and code-generation testing | Very high | Track generator version, options, target and language subset. Validate implementation-defined behavior before cross-compiler comparison. |
| Clang fuzzing / clang-fuzzer | Frontend robustness and crash discovery | Medium | Confirm that the harness actually exercises C mode and the desired C23 options. A C++-input fuzzer is not automatically a C23 fuzzer. |
| [Compiler-RT tests](https://github.com/llvm/llvm-project/tree/main/compiler-rt/test) | Runtime libraries, builtins and sanitizer integration | Medium | Run only relevant components for the selected target and runtime configuration. |
| [Newlib tests](https://sourceware.org/git/?p=newlib-cygwin.git) | libc and embedded/alternative runtime integration | Medium | Requires an appropriate target configuration and sysroot. |

### 4.1 Conformance and conventional regression suites

**stdtests** and **c-testsuite** are useful starting points for portable language and library tests. Preserve upstream test identifiers and add local metadata for C23 status, expected diagnostics, target requirements and known limitations.

**GCC testsuite** and **Clang tests** provide a large collection of mature frontend and compiler regressions. Import selectively. A test that expects a GCC extension, Clang diagnostic wording or a particular target feature should not be mislabeled as an ISO C23 conformance test.

The **LLVM test-suite** is best used for whole-program compilation, execution and performance workloads. It complements, rather than replaces, focused language tests.

### 4.2 Generated-program testing

**Csmith** is useful for differential testing because it generates C programs intended to avoid undefined behavior under its supported model. It is not a dedicated C23 feature generator, so pair it with hand-written C23 tests and other generators.

**YARPGen** focuses on generating programs that exercise compiler optimizations. It belongs in optimization and code-generation testing, with its own generator configuration and validity checks.

**Reify** and similar semantics-aware generators can broaden generated testing in the language subset they support. Record those limits explicitly.

**EMI / Orion** adds a different testing strategy: derive variants that should behave equivalently for a chosen input set, then check that compilation preserves that relationship. Retain the original program, input set, coverage data and transformation history so a failure can be reproduced.

**Orange3** and **Quest** should be treated as specialized components. Before making either a mandatory dependency, verify its exact source repository, current interface, supported targets and assumptions. Orange3 should be scoped to the workload it actually generates; Quest should be scoped to the ABI and calling-convention properties it actually tests.

### 4.3 Runtime and security-oriented suites

Use **glibc** and **Newlib** in separate runtime-integration lanes. Their tests depend on libc implementation, target, sysroot and build environment. Record all of those in the result.

Use **Compiler-RT** tests for the runtime components relevant to your toolchain, such as builtins and sanitizer support. Keep runtime-library failures distinguishable from frontend and optimizer failures.

Use **Juliet** for security-oriented diagnostics, robustness and instrumentation experiments. It is not a direct C23 conformance oracle, and intentionally vulnerable examples should not be interpreted as ordinary well-defined differential tests.

For any **Clang fuzzer**, verify the actual input language and driver configuration. Fuzzing Clang's C++ parser does not establish C23 C-parser coverage.

## 5. Central differential-testing engine

The central engine should accept a normalized test description and fan it out to compiler adapters.

```text
                 TEST PROGRAM + METADATA
                           |
                    TEST CLASSIFIER
                           |
             +-------------+-------------+
             |             |             |
          YOUR CC         GCC          CLANG
             |             |             |
          Binary A      Binary B      Binary C
             |             |             |
             +-------------+-------------+
                           |
                    ISOLATED EXECUTION
                           |
                  CAPTURE OBSERVABLES
                           |
                    RESULT CLASSIFIER
                           |
                 PASS / FAIL / INCONCLUSIVE
```

### 5.1 Compiler matrix

Start with a manageable matrix:

| Compiler | Language mode | Optimization levels |
|---|---|---|
| Your compiler | Strict C23 | `-O0`, `-O2`, `-O3` |
| GCC | Strict C23 | `-O0`, `-O2`, `-O3` |
| Clang | Strict C23 | `-O0`, `-O2`, `-O3` |

Use the compiler's supported C23 mode spelling. GCC and Clang commonly expose this as `-std=c23`; check each pinned compiler version rather than assuming option support is identical.

Keep GNU extensions in a separate test lane. Do not silently mix `gnu23` results with strict ISO C23 conformance results.

A normalized internal configuration might contain:

```yaml
language: c
standard: c23
extensions: disabled
optimization: O2
target: x86_64-unknown-linux-gnu
sysroot: /opt/sysroots/x86_64
warnings_as_errors: false
sanitizers: []
```

Each adapter translates this configuration into compiler-specific options. Save the final expanded command line in every test result.

### 5.2 What to capture

For every compile and execution attempt, record:

- Compiler name, version, build identifier and executable digest.
- Source corpus, upstream revision and local test identifier.
- Full compiler command line and environment.
- Target triple, ABI, sysroot and relevant library versions.
- Compilation exit status and diagnostics.
- Program exit status and termination reason.
- Standard output and standard error.
- Runtime duration and resource-limit events.
- Generated binaries and relevant intermediate artifacts.
- Test metadata, generator seed and input files.

Normalize only what is necessary. Preserve raw logs and outputs alongside normalized comparison results.

### 5.3 Comparison rules

For eligible, self-contained executable tests, compare:

1. Successful compilation versus expected compilation failure.
2. Exit status.
3. Standard output, according to the test's declared comparison policy.
4. Explicit self-checking assertions or expected state.
5. Other declared observable effects.

Do not compare diagnostic text byte-for-byte unless the test is specifically about diagnostic content. Diagnostics should usually be classified by expected category, location or required message fragment.

Do not compare behavior blindly when the program depends on implementation-defined behavior, unspecified behavior, undefined behavior, environment, locale, timing, filesystem ordering or external state. Such tests need a declared policy, controlled environment or a different oracle.

### 5.4 Result classification

Use explicit result states rather than one generic pass/fail value:

| Result | Meaning |
|---|---|
| `PASS` | The test met its declared expectation. |
| `FAIL_COMPILE` | Compilation result violated the test expectation. |
| `FAIL_DIAGNOSTIC` | Required diagnostic behavior was not met. |
| `FAIL_RUNTIME` | Execution or self-checking result violated the expectation. |
| `FAIL_DIFFERENTIAL` | Eligible implementations produced inconsistent observable results. |
| `CRASH_COMPILER` | The compiler crashed or failed internally. |
| `TIMEOUT` | The compile or execution exceeded its limit. |
| `RESOURCE_LIMIT` | The test exceeded a declared memory, process or output limit. |
| `ENVIRONMENT_ERROR` | The runner, target environment, linker or runtime setup failed. |
| `INCONCLUSIVE` | The test's semantics or oracle do not support a reliable verdict. |
| `UNSUPPORTED` | The compiler or target does not claim the tested feature. |

Never count `INCONCLUSIVE`, `UNSUPPORTED` or `ENVIRONMENT_ERROR` as a compiler pass.

### 5.5 Interpreting disagreements

| Your compiler | GCC | Clang | Initial interpretation |
|---|---|---|---|
| Pass | Pass | Pass | Agreement; still not a proof of conformance. |
| Fail | Pass | Pass | Strong candidate for investigation. |
| Pass | Fail | Fail | Investigate the test, target assumptions and reference compiler support. |
| Disagree | Disagree | Disagree | Inconclusive until the standard and implementation choices are checked. |

A two-to-one result is a triage heuristic, not a standards oracle. Consult the normative standard and relevant defect reports before filing a confirmed compiler bug.

### 5.6 Self-differential optimization testing

Compare your own compiler at multiple optimization levels:

```text
same source program
      |
      +---- compile at -O0 ---- execute ---- record result
      |
      +---- compile at -O2 ---- execute ---- record result
      |
      +---- compile at -O3 ---- execute ---- record result
                                      |
                              compare observables
```

For a program with defined behavior, a change in observable behavior across optimization levels is a strong miscompilation signal. The test must still control implementation-defined choices and external dependencies.

## 6. Test metadata format

Every test should have machine-readable metadata. A simple initial schema could look like this:

```yaml
id: c23.expressions.integer-constant-expression.001
source: integer_constant_expression.c
origin:
  project: local
  revision: null
language: c
standard: c23
category: conformance
features:
  - integer-constant-expressions
expected:
  compile: success
  execution: success
  stdout: exact
  exit_code: 0
oracle:
  type: normative-and-self-checking
behavior:
  defined: true
requirements:
  targets:
    - x86_64-unknown-linux-gnu
  libc: any
compiler_matrix:
  reference_compilers: true
  optimization_levels:
    - O0
    - O2
    - O3
labels:
  - presubmit
  - c23
```

For a generated test, additionally record:

```yaml
generator:
  name: csmith
  version: "pinned-version"
  seed: 123456789
  options: []
  validity_notes: "Generator-defined assumptions and supported language subset"
```

The metadata should describe the test's semantics and oracle, not merely how to invoke it.

## 7. Repository layout

A practical starting layout:

```text
c23-test-infra/
├── README.md
├── config/
│   ├── compilers.yaml
│   ├── targets.yaml
│   ├── schedules.yaml
│   └── limits.yaml
├── schemas/
│   └── test.schema.json
├── adapters/
│   ├── gcc/
│   ├── clang/
│   ├── c-testsuite/
│   ├── gcc-testsuite/
│   ├── llvm-test-suite/
│   ├── csmith/
│   ├── yarpgen/
│   └── runtime/
├── tests/
│   ├── c23/
│   ├── diagnostics/
│   ├── regression/
│   ├── abi/
│   ├── runtime/
│   └── robustness/
├── generators/
│   ├── csmith/
│   ├── yarpgen/
│   ├── reify/
│   └── emi/
├── runner/
│   ├── scheduler/
│   ├── compiler_adapters/
│   ├── executor/
│   └── result_classifier/
├── triage/
│   ├── reducer/
│   ├── deduplicator/
│   └── reports/
├── database/
└── ci/
    ├── presubmit/
    ├── nightly/
    └── weekly/
```

Keep upstream corpora pinned to explicit revisions. Store local patches separately, and make it possible to identify whether a failing test came from upstream or from a local modification.

## 8. CI schedule

Do not run every test on every commit. Use tiers.

### Presubmit: fast and deterministic

Run on every change:

- Core C23 feature tests.
- Small `c-testsuite` subset.
- Confirmed compiler regression tests.
- Focused parser and diagnostic tests.
- Small ABI smoke tests.
- Selected `-O0` and `-O2` self-differential tests.

The presubmit lane should be reproducible and quick enough to be part of the development loop.

### Nightly: broader validation

Run daily:

- Full local C23 conformance corpus.
- Selected GCC and Clang testsuite imports.
- Csmith with recorded seeds.
- YARPGen optimization tests.
- EMI/Orion transformations.
- All supported optimization levels.
- Broader ABI and runtime tests.
- Sanitizer-enabled test runs where supported.

### Weekly: expensive and broad

Run weekly or on dedicated workers:

- Larger random-generation campaigns.
- Additional target architectures and ABIs.
- glibc and Newlib integration tests.
- LLVM whole-program test-suite workloads.
- Compiler-RT tests.
- Long-running stress and compile-time benchmarks.
- Broader Juliet security and robustness experiments.

A failure in a slow or environment-sensitive lane should be recorded and triaged, but should not automatically block unrelated work until the lane is stable and its oracle is trusted.

## 9. Failure reduction and triage

A random failure is useful only if it can be reproduced and understood.

For every failure:

1. Preserve the original source, input data, random seed and exact commands.
2. Re-run the test in the same pinned environment.
3. Establish whether the failure is deterministic.
4. Determine whether the problem occurs during parsing, semantic analysis, optimization, code generation, linking or execution.
5. Reduce the test while preserving the failure.
6. Check the standard and implementation-defined choices relevant to the reduced case.
7. Classify the issue and create a permanent regression test when confirmed.

Useful reduction tools include C-Reduce for C source minimization and generator-specific reduction facilities where available. Reduction must preserve the failure predicate, not merely produce a smaller program.

Deduplicate reports using a combination of normalized source, compiler stage, failure signature, target, optimization level and stack trace. Do not merge failures solely because their first diagnostic line matches.

## 10. Execution isolation and reproducibility

Generated programs and imported tests should be treated as untrusted inputs to the test runner.

Run compilation and execution jobs with:

- No network access unless a test explicitly requires it.
- Dedicated temporary working directories.
- CPU-time and wall-clock limits.
- Memory and process-count limits.
- File-size and output-size limits.
- A controlled environment and locale.
- Read-only access to pinned toolchains and corpora where possible.
- Cleanup after each job.

For reproducibility, pin compiler versions, target configuration, sysroot, generator versions, seeds and test-corpus commits. Keep raw artifacts for every failure and a representative sample of passing generated cases.

## 11. Metrics and dashboards

Track more than a single pass percentage.

Recommended metrics:

- C23 feature coverage: tested features and clauses, with status and evidence.
- Valid-program acceptance rate.
- Invalid-program diagnostic rate.
- Compiler crash rate.
- Differential mismatch rate, partitioned by generator and compiler stage.
- Confirmed miscompilation count.
- New versus recurring regression failures.
- Runtime and ABI test coverage by target.
- Generator throughput and unique failure yield.
- Median and tail compile times.
- Flaky-test rate and environment-error rate.

Keep **conformance**, **robustness**, **differential correctness**, **runtime integration** and **performance** as separate dashboard dimensions. A compiler can be fast but incorrect, robust but non-conforming, or conforming in one target configuration but not another.

## 12. Recommended implementation order

Build the infrastructure incrementally.

### Phase 1: runner and reproducible baseline

- Define the test metadata schema.
- Implement compiler adapters for your compiler, GCC and Clang.
- Add compile-only and compile-and-run test modes.
- Capture versions, commands, diagnostics, outputs and exit codes.
- Add deterministic regression tests and a basic report.

### Phase 2: C23 conformance corpus

- Add local tests organized by C23 feature.
- Integrate selected `stdtests` and `c-testsuite` tests.
- Import carefully selected GCC and Clang frontend tests.
- Add expected-diagnostic handling.
- Track coverage by feature and standard clause.

### Phase 3: differential and generated testing

- Integrate Csmith and YARPGen with pinned versions and reproducible seeds.
- Add self-differential testing across optimization levels.
- Add failure deduplication and source reduction.
- Introduce Reify and EMI/Orion where their supported semantics fit the target compiler.

### Phase 4: ABI, runtime and whole-program validation

- Integrate Quest after validating its target and ABI scope.
- Add libc integration for supported sysroots.
- Add relevant Compiler-RT tests.
- Integrate selected LLVM test-suite workloads.
- Expand target and optimization matrices.

### Phase 5: continuous fuzzing and quality gates

- Run long-lived generation campaigns on dedicated workers.
- Promote every confirmed failure to the regression corpus.
- Establish stable pass/fail gates for each lane.
- Track feature coverage and failure yield over time.

## 13. Core design rules

1. **The C standard is the conformance authority.** GCC and Clang are comparison points, not votes that override the standard.
2. **Separate test purposes.** Conformance, diagnostics, runtime integration, security robustness and performance need different oracles.
3. **Record every assumption.** Language mode, target, ABI, sysroot, implementation-defined choices, environment and generator seed belong in the test record.
4. **Never silently compare undefined behavior.** A differential mismatch is meaningful only when the test's behavior is suitable for comparison.
5. **Preserve upstream provenance.** Pin source revisions and keep local changes identifiable.
6. **Make failures reproducible.** Save commands, versions, source, inputs, seeds and artifacts.
7. **Turn confirmed bugs into regression tests.** A bug that can return is a bug the test infrastructure forgot.
8. **Do not confuse coverage with correctness.** A large test count is not evidence that every C23 requirement has been validated.

---

## Reference links

- [ISO C working group (WG14) documents](https://www.open-std.org/jtc1/sc22/wg14/)
- [GCC testsuite](https://github.com/gcc-mirror/gcc/tree/master/gcc/testsuite)
- [stdtests](https://github.com/winspool/stdtests)
- [c-testsuite](https://github.com/c-testsuite/c-testsuite)
- [glibc](https://sourceware.org/git/?p=glibc.git)
- [LLVM test-suite](https://github.com/llvm/llvm-test-suite)
- [Clang tests](https://github.com/llvm/llvm-project/tree/main/clang/test)
- [Compiler-RT tests](https://github.com/llvm/llvm-project/tree/main/compiler-rt/test)
- [Newlib](https://sourceware.org/git/?p=newlib-cygwin.git)
- [Csmith](https://github.com/csmith-project/csmith)
- [YARPGen](https://github.com/intel/yarpgen)
- [NIST Juliet Test Suite](https://samate.nist.gov/SARD/test-suites/112)
