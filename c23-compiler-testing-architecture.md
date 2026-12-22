# C23 Compiler Testing Infrastructure

## Scope and design goals

This document describes the test infrastructure for a custom, native-target C23 compiler. The infrastructure is written in C23, lives inside the compiler repository, and tests the candidate compiler against GCC and LLVM/Clang.

The framework is responsible for:

- Running curated C23 conformance and regression tests.
- Compiling and executing eligible tests with the candidate compiler, GCC, and Clang.
- Comparing compiler diagnostics and observable program behavior without treating a reference compiler as an infallible oracle.
- Driving external test generators such as Csmith and YARPGen.
- Preserving, replaying, classifying, and reducing failures.
- Producing machine-readable and human-readable results.
- Testing the framework itself so that harness defects are not misreported as compiler defects.

The framework does not define the compiler's implementation plan, and it does not depend on compiler-private frontend, IR, optimizer, or backend data structures.

## 1. Architectural overview

```text
                    ┌───────────────────────────────┐
                    │          ctest CLI            │
                    │ config · filters · commands  │
                    └───────────────┬───────────────┘
                                    │
                    ┌───────────────▼───────────────┐
                    │       Test orchestration     │
                    │ discovery · registry · jobs  │
                    │ scheduler · test lifecycle   │
                    └───────────────┬───────────────┘
                                    │
          ┌─────────────────────────┼─────────────────────────┐
          │                         │                         │
┌─────────▼─────────┐    ┌──────────▼──────────┐    ┌─────────▼─────────┐
│ Compiler adapters │    │   Execution layer   │    │  Corpus/generator │
│ candidate/GCC/    │    │ process/workspace/  │    │ manifests/imports │
│ Clang             │    │ capture/timeout     │    │ Csmith/YARPGen/EMI│
└─────────┬─────────┘    └──────────┬──────────┘    └─────────┬─────────┘
          │                         │                         │
          └─────────────────────────┼─────────────────────────┘
                                    │
                    ┌───────────────▼───────────────┐
                    │        Validation engine     │
                    │ conformance · differential    │
                    │ metamorphic · classification │
                    └───────────────┬───────────────┘
                                    │
                    ┌───────────────▼───────────────┐
                    │      Failure management      │
                    │ replay · reduction · storage │
                    │ regression promotion         │
                    └───────────────┬───────────────┘
                                    │
                    ┌───────────────▼───────────────┐
                    │           Reporting           │
                    │ terminal · JSONL · JUnit      │
                    └───────────────────────────────┘
```

### Architectural rules

1. The test framework invokes compilers through their executable interfaces. It does not link against compiler internals.
2. Compiler adapters translate a common compile request into compiler-specific argument vectors.
3. The runner, differential engine, persistence layer, and reporter communicate through stable test/result structures.
4. A test result records what happened. A separate classifier interprets the result. A differential mismatch is not automatically a confirmed compiler defect.
5. Every test execution has an isolated workspace and a reproducible record of its inputs and environment.
6. The C23 core is kept separate from operating-system services. Process creation, filesystem operations, clocks, and threads are not provided by the C23 language standard and therefore belong behind a platform interface.

## 2. Repository layout

```text
compiler/
├── src/                         # Compiler implementation
│   ├── frontend/
│   ├── semantic/
│   ├── ir/
│   ├── optimizer/
│   ├── backend/
│   └── driver/
│
├── testing/
│   ├── include/
│   │   ├── test_types.h
│   │   ├── compiler.h
│   │   ├── process.h
│   │   ├── platform.h
│   │   ├── manifest.h
│   │   ├── result_store.h
│   │   └── generator.h
│   │
│   ├── core/
│   │   ├── main.c
│   │   ├── config.c
│   │   ├── registry.c
│   │   ├── discovery.c
│   │   ├── scheduler.c
│   │   └── runner.c
│   │
│   ├── compiler/
│   │   ├── compiler.c
│   │   ├── candidate.c
│   │   ├── gcc.c
│   │   ├── clang.c
│   │   └── flags.c
│   │
│   ├── execution/
│   │   ├── process.c
│   │   ├── workspace.c
│   │   ├── capture.c
│   │   └── timeout.c
│   │
│   ├── platform/
│   │   ├── platform.c
│   │   ├── process_posix.c
│   │   ├── filesystem_posix.c
│   │   ├── threads_posix.c
│   │   └── clock_posix.c
│   │
│   ├── differential/
│   │   ├── compare.c
│   │   ├── oracle.c
│   │   ├── classify.c
│   │   └── normalize.c
│   │
│   ├── corpus/
│   │   ├── manifest.c
│   │   ├── import.c
│   │   ├── tags.c
│   │   └── provenance.c
│   │
│   ├── fuzz/
│   │   ├── generator.c
│   │   ├── csmith_adapter.c
│   │   ├── yarpgen_adapter.c
│   │   ├── emi_adapter.c
│   │   ├── seed_store.c
│   │   └── replay.c
│   │
│   ├── reduction/
│   │   ├── reducer.c
│   │   ├── predicates.c
│   │   └── minimize.c
│   │
│   ├── storage/
│   │   ├── result_store.c
│   │   ├── failure_store.c
│   │   └── jsonl.c
│   │
│   ├── reporting/
│   │   ├── terminal.c
│   │   ├── json.c
│   │   ├── junit.c
│   │   └── summary.c
│   │
│   └── suites/
│       ├── c23/
│       ├── regression/
│       ├── imported/
│       └── harness/
│
├── tests/                       # Tests of the test framework
│   ├── unit/
│   ├── integration/
│   └── fixtures/
│
└── artifacts/                   # Local run output; normally ignored by Git
    ├── runs/
    ├── failures/
    ├── minimized/
    └── reports/
```

The exact source-file split can change, but the dependency boundaries should remain stable.

## 3. Module responsibilities and interfaces

| Module | Responsibility | Main interface |
|---|---|---|
| `config` | Parse CLI options and configuration | `config_load()` |
| `registry` | Hold discovered test definitions | `test_register()` |
| `discovery` | Find manifests and source files | `test_discover()` |
| `manifest` | Parse and validate test metadata | `manifest_load()` |
| `compiler` | Select and invoke compiler adapters | `compiler_compile()` |
| `process` | Spawn and supervise child processes | `process_spawn()` |
| `workspace` | Create and clean per-job directories | `workspace_create()` |
| `scheduler` | Schedule jobs with bounded concurrency | `scheduler_run()` |
| `runner` | Apply test lifecycle and dependencies | `test_run()` |
| `differential` | Compare valid result pairs | `diff_compare()` |
| `classifier` | Assign failure categories | `failure_classify()` |
| `generator` | Obtain generated source tests | `generator_generate()` |
| `reducer` | Minimize reproducible failures | `reduce_testcase()` |
| `storage` | Persist runs and failures | `result_store()` |
| `reporting` | Render results | `report_generate()` |
| `platform` | Expose native OS services | `platform_*()` |

### Dependency direction

```text
CLI/config
   ↓
Discovery/registry/scheduler
   ↓
Runner
   ├── Compiler adapters ── Process/platform
   ├── Workspace/platform
   ├── Differential/classifier
   ├── Generator adapters
   └── Result storage
          ↓
       Reporting
```

The compiler adapters must not depend on the differential engine or reporter. The reporter must not execute tests. The storage layer must not decide whether a compiler is correct.

## 4. Shared data model

The following is a starting interface sketch. Production code should document ownership for every allocated string and buffer, use checked size arithmetic, and provide explicit destruction functions. Result objects should own their captured output, or refer to immutable buffers with clearly defined lifetimes.

`testing/include/test_types.h`:

```c
#ifndef TESTING_TEST_TYPES_H
#define TESTING_TEST_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    TEST_COMPILE_PASS,
    TEST_COMPILE_FAIL,
    TEST_COMPILE_DIAGNOSTIC,
    TEST_RUN_PASS,
    TEST_DIFFERENTIAL,
    TEST_FUZZ,
    TEST_REGRESSION
} TestKind;

typedef enum {
    TEST_STATUS_PASS,
    TEST_STATUS_FAIL,
    TEST_STATUS_SKIP,
    TEST_STATUS_XFAIL,
    TEST_STATUS_UNRESOLVED,
    TEST_STATUS_TIMEOUT,
    TEST_STATUS_CRASH,
    TEST_STATUS_INFRA_ERROR
} TestStatus;

typedef enum {
    COMPILER_CANDIDATE,
    COMPILER_GCC,
    COMPILER_CLANG
} CompilerKind;

typedef enum {
    OPT_O0,
    OPT_O1,
    OPT_O2,
    OPT_O3,
    OPT_OS
} OptimizationLevel;

typedef struct {
    const char *id;
    const char *source_path;
    const char *category;
    const char *standard;
    TestKind kind;
    uint64_t timeout_ms;
    bool requires_runtime;
    bool requires_differential;
} TestCase;

typedef struct {
    int exit_code;
    int signal_number;
    bool exited;
    bool timed_out;
    bool output_truncated;
    char *stdout_data;
    size_t stdout_size;
    char *stderr_data;
    size_t stderr_size;
} ProcessResult;

typedef struct {
    const char *test_id;
    CompilerKind compiler;
    OptimizationLevel optimization;
    TestStatus status;
    int compiler_exit_code;
    int program_exit_code;
    uint64_t duration_ms;
    const char *failure_id;
} TestResult;

#endif
```

Compiler process status and compiled-program status are separate facts. Do not reuse a single `exit_code` field for both. A process result should also distinguish normal exit, signal termination, timeout, spawn failure, and output truncation.

## 5. Compiler adapter interface

All compiler implementations conform to one interface. The runner deals with normalized requests; each adapter owns compiler-specific flags and command-line conventions.

`testing/include/compiler.h`:

```c
#ifndef TESTING_COMPILER_H
#define TESTING_COMPILER_H

#include "test_types.h"

typedef struct Compiler Compiler;

typedef struct {
    const char *source_path;
    const char *output_path;
    const char *standard_mode;       /* e.g. "c23" */
    const char *target;              /* native target for this framework */
    OptimizationLevel optimization;
    bool warnings_as_errors;
} CompileRequest;

typedef struct {
    bool success;
    int exit_code;
    char *stdout_data;
    size_t stdout_size;
    char *stderr_data;
    size_t stderr_size;
    uint64_t duration_ms;
} CompileResult;

typedef struct {
    const char *name;
    const char *executable_path;
    const char *version_string;
    CompilerKind kind;
} CompilerInfo;

typedef struct {
    CompileResult (*compile)(Compiler *, const CompileRequest *);
    CompilerInfo (*get_info)(Compiler *);
    void (*destroy)(Compiler *);
} CompilerOps;

struct Compiler {
    const CompilerOps *ops;
    void *implementation;
};

CompileResult compiler_compile(
    Compiler *compiler,
    const CompileRequest *request
);

CompilerInfo compiler_get_info(Compiler *compiler);
void compiler_destroy(Compiler *compiler);

#endif
```

Implement these adapters:

```text
testing/compiler/
├── candidate.c
├── gcc.c
├── clang.c
└── compiler.c
```

The adapters should:

- Record the resolved executable path and version.
- Construct an argument vector, never a shell command string.
- Use the requested C23 language mode explicitly.
- Apply equivalent common settings where possible.
- Keep compiler-specific flags in adapter configuration.
- Preserve the complete argument vector in run metadata.
- Return a result for unsuccessful compilation, signal termination, and timeout rather than terminating the harness.

Do not assume `-O2` or `-O3` means the same internal optimization pipeline in all compilers. The flags identify requested configurations; they do not prove equivalent transformations.

## 6. Native platform and process layer

C23 does not standardize process creation, filesystem traversal, directory creation, clocks, or threading. Since the framework is native-targeted, isolate these services behind a small platform interface. The core test engine remains C23; the platform implementation uses the host operating system API.

For a POSIX host, the process implementation can use:

- `posix_spawn()` or `fork()` plus `execve()` to start processes.
- `waitpid()` to collect process state.
- Pipes plus `poll()` to capture stdout and stderr without deadlock.
- Process groups to terminate descendants after a timeout.
- Resource limits where available.
- `clock_gettime()` for monotonic duration measurement.
- POSIX filesystem and thread APIs behind platform wrappers.

A Windows host would provide a separate native implementation. No compiler adapter should know which process API is used.

`testing/include/process.h`:

```c
#ifndef TESTING_PROCESS_H
#define TESTING_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *executable;
    char *const *argv;       /* argv[0] included; NULL terminated */
    char *const *envp;       /* NULL means inherit configured environment */
    const char *working_directory;
    uint64_t timeout_ms;
    size_t max_stdout_bytes;
    size_t max_stderr_bytes;
} ProcessSpec;

typedef enum {
    PROCESS_EXITED,
    PROCESS_SIGNALED,
    PROCESS_TIMED_OUT,
    PROCESS_SPAWN_ERROR
} ProcessTermination;

typedef struct {
    ProcessTermination termination;
    int exit_code;
    int signal_number;
    int spawn_error;
    bool output_truncated;
    char *stdout_data;
    size_t stdout_size;
    char *stderr_data;
    size_t stderr_size;
    uint64_t duration_ms;
} ProcessOutput;

ProcessOutput process_spawn(const ProcessSpec *spec);
void process_output_destroy(ProcessOutput *output);

#endif
```

### Process invariants

- Pass arguments as an array. Never interpolate paths or flags into a shell command.
- Drain stdout and stderr concurrently to avoid pipe deadlocks.
- Bound captured output and record when truncation occurs.
- Enforce a timeout using a monotonic clock.
- On timeout, terminate the complete process group or job object, not only the immediate parent.
- Distinguish a spawn error from a child process that exits unsuccessfully.
- Clean up pipes, child processes, and workspace resources on every exit path.
- Apply execution limits to generated programs. Native execution does not mean generated code should inherit unrestricted host privileges.

## 7. Test manifests and corpus metadata

Each curated test has a source file and a small declarative manifest. Discovery locates manifests; manifest parsing validates them; the scheduler receives normalized test definitions.

Example `basic.ctest`:

```ini
id = c23.constexpr.basic
standard = c23
category = constexpr
kind = compile_run
source = basic.c
expected_compile = success
expected_exit = 0
optimization = O0,O2,O3
differential = true
requires_runtime = true
timeout_ms = 10000
```

Example `basic.c`:

```c
constexpr int answer = 42;

int main(void)
{
    return answer == 42 ? 0 : 1;
}
```

The manifest format should support only the features needed for test metadata:

- Strings and paths.
- Integers and booleans.
- Enumerated test kinds and expectations.
- Lists of optimization levels and tags.
- Comments.
- Optional capability requirements and expected failures.

Do not turn the manifest into a general-purpose scripting language.

A normalized manifest structure can look like this:

```c
typedef struct {
    char *id;
    char *source_path;
    char *standard;
    char *category;
    TestKind kind;
    OptimizationLevel *optimization_levels;
    size_t optimization_count;
    int expected_program_exit;
    uint64_t timeout_ms;
    bool requires_runtime;
    bool differential;
} TestManifest;
```

### Corpus organization

```text
testing/suites/
├── c23/
│   ├── lexical/
│   ├── preprocessing/
│   ├── declarations/
│   ├── types/
│   ├── expressions/
│   ├── statements/
│   ├── functions/
│   ├── initialization/
│   ├── constexpr/
│   ├── enums/
│   ├── attributes/
│   ├── atomics/
│   ├── bitint/
│   ├── typeof/
│   ├── unicode/
│   └── standard-library/
├── regression/
├── imported/
│   ├── csmith/
│   ├── yarpgen/
│   ├── stdtests/
│   ├── c-testsuite/
│   ├── clang/
│   ├── gcc/
│   ├── compiler-rt/
│   ├── glibc/
│   ├── newlib/
│   ├── juliet/
│   └── emi/
└── harness/
```

Keep imported upstream suites distinguishable from locally authored tests. Record upstream repository, revision, license, local patches, and import date. Avoid editing upstream tests in place; put harness-specific adaptations in a separate overlay or manifest layer.

### Test categories

Every C23 feature area should include appropriate combinations of:

| Category | Purpose |
|---|---|
| Positive syntax | Valid source is accepted |
| Negative syntax | Invalid source is rejected |
| Constraint/semantic | Required constraints and type rules are enforced |
| Diagnostics | Required diagnostic properties are checked |
| Constant evaluation | Constant-expression rules are tested |
| Runtime | Observable behavior is correct |
| Optimization | Defined observable behavior is preserved |

The feature map should link standard requirements to test IDs. Corpus pass rate and language-feature coverage are separate metrics.

## 8. Test kinds and expectations

The runner should support explicit test kinds rather than inferring meaning from filenames.

| Test kind | Expected behavior |
|---|---|
| `compile_pass` | Translation succeeds |
| `compile_fail` | Translation is rejected |
| `diagnostic` | Diagnostics satisfy stated checks |
| `compile_run` | Translation succeeds and executable meets runtime expectations |
| `differential` | Eligible implementations are compared |
| `fuzz` | Generated input enters the ordinary test pipeline |
| `regression` | Previously recorded behavior remains fixed |

A test can specify a supported set of compilers and optimization levels. Unsupported configurations should be reported as skipped or unsupported, not silently counted as passes.

Expected-failure annotations need an owner/reason and should be visible in reports. An unexpected pass should be reported as an XPASS condition so stale expected failures do not remain unnoticed.

## 9. Job model and scheduler

A test is a description; a job is one concrete action. For example, one source file tested with three compilers and five optimization levels generates up to fifteen compilation jobs, followed by runtime jobs for successful compilations.

```c
typedef enum {
    JOB_COMPILE,
    JOB_EXECUTE,
    JOB_COMPARE
} JobKind;

typedef struct {
    uint64_t job_id;
    JobKind kind;
    const TestManifest *test;
    CompilerKind compiler;
    OptimizationLevel optimization;
    uint64_t dependency_job_id;
} TestJob;
```

The scheduler uses bounded concurrency. A worker takes a ready job, executes it, stores its result, and releases dependent jobs when their prerequisites complete.

Example dependency chain:

```text
compile(candidate, O2) ──► execute(candidate, O2) ──┐
compile(GCC, O2)       ──► execute(GCC, O2)       ──┼──► compare(O2)
compile(Clang, O2)     ──► execute(Clang, O2)     ──┘
```

A compile failure prevents dependent execution jobs from running. It does not prevent independent compiler jobs from completing.

The scheduler must provide:

- Configurable worker count.
- Bounded process count and memory pressure.
- Stable job IDs and deterministic result association.
- Dependency tracking.
- Cancellation and cleanup behavior.
- Per-job timeout handling.
- A serial mode for debugging and deterministic reproduction.

## 10. Test execution lifecycle

```text
Load configuration
       │
       ▼
Discover manifests and generated tests
       │
       ▼
Validate metadata and test prerequisites
       │
       ▼
Expand tests into compiler/configuration jobs
       │
       ▼
Schedule ready jobs
       │
       ▼
Create isolated workspace
       │
       ▼
Compile with candidate, GCC, and Clang
       │
       ▼
Capture compile outcomes and diagnostics
       │
       ├── Compile failure/crash/timeout ──► classify and persist
       │
       ▼
Execute eligible binaries under limits
       │
       ▼
Capture exit status, stdout, stderr, and duration
       │
       ▼
Check semantic eligibility and compare results
       │
       ▼
Classify outcome and persist artifacts
       │
       ▼
Generate reports
```

Each job receives a unique workspace. A workspace contains the source or source reference, generated output, command metadata, captured logs, and a small metadata record. Compiler outputs from different compilers or optimization levels must never overwrite each other.

## 11. Differential validation and oracle model

The differential engine compares evidence; it does not assume that GCC or Clang is always right.

### Comparison stages

**Compilation comparison**

- Compilation success or failure.
- Compiler crash or timeout.
- Diagnostic presence and selected diagnostic properties.
- Exit status.

**Runtime comparison**

- Program exit status.
- Standard output.
- Test-defined observable behavior.
- Runtime crash or timeout.

Do not blindly compare compiler stderr with program stderr. They belong to different stages. Diagnostic comparison should use test-defined checks, such as required message patterns, source locations, or diagnostic classes, rather than requiring identical wording across compilers.

**Optimization comparison**

For a program whose behavior is defined, compare the candidate's behavior across optimization levels and compare each reference compiler's behavior across its own optimization levels. An optimization mismatch is evidence of a possible compiler bug, not automatically proof of one.

**Cross-compiler comparison**

Compare candidate, GCC, and Clang at corresponding requested configurations. Record all observations, including disagreements among reference compilers.

### Oracle categories

| Oracle | Role |
|---|---|
| Specification oracle | Expected result derived from C23 requirements; highest authority |
| Differential oracle | Finds implementation disagreements |
| Metamorphic oracle | Checks relations that should hold across equivalent transformations |

### Semantic eligibility

Before treating differing runtime results as evidence of miscompilation, the test must be eligible for that comparison. Record whether the source has:

- Undefined behavior.
- Implementation-defined behavior relevant to the observed result.
- Unspecified behavior relevant to the observed result.
- Unspecified evaluation order that changes the permitted outcomes.
- Environment or library dependencies.
- Floating-point settings or environment dependencies.

Csmith-generated tests should use its defined-behavior generation constraints and be handled according to the generator's guarantees. Do not use a program with undefined behavior as proof that one compiler is wrong.

Use a structured oracle decision:

```c
typedef enum {
    ORACLE_MATCH,
    ORACLE_MISMATCH,
    ORACLE_INCONCLUSIVE,
    ORACLE_INVALID_TEST
} OracleDecision;
```

`ORACLE_MISMATCH` means the observations conflict under the test's stated semantics. It still may require human or specification-based confirmation before becoming a confirmed compiler defect.

## 12. Fuzzing and generated tests

All generators should feed ordinary source files into the same manifest/job/execution pipeline. The generator layer should not have its own separate compiler runner.

```c
typedef struct Generator Generator;

typedef struct {
    const char *name;
    bool (*initialize)(Generator *generator);
    bool (*generate)(
        Generator *generator,
        uint64_t seed,
        const char *output_path
    );
    void (*shutdown)(Generator *generator);
    void *implementation;
} GeneratorOps;

struct Generator {
    const GeneratorOps *ops;
};
```

Adapters should be provided for:

- **Csmith:** randomized C programs intended for compiler testing, with defined-behavior constraints.
- **YARPGen:** generated programs aimed at stressing compiler optimizations and code generation.
- **EMI:** equivalence-modulo-input transformations for validating optimization behavior.
- **Custom C23 generator:** targeted generation for newer language features and feature interactions.

The custom generator should focus on supported and partially supported C23 areas such as bit-precise integer types, `constexpr`, `typeof` and `typeof_unqual`, fixed-underlying-type enumerations, standard attributes, preprocessing additions, and relevant initializer forms.

For every generated testcase, persist:

- Generator name and version.
- Seed and generator arguments.
- Source hash and source file.
- Candidate/reference compiler versions.
- Complete compiler argument vectors.
- Optimization level.
- Host and runtime metadata.
- Result and failure classification.

A generated failure must be replayable without invoking the generator again.

## 13. Failure classification and reduction

Use separate namespaces for compiler failures and infrastructure failures.

```text
COMPILER_FAILURE
├── FRONTEND
├── DIAGNOSTIC
├── SEMANTIC
├── CODEGEN
├── OPTIMIZER
└── RUNTIME

INFRASTRUCTURE_FAILURE
├── PROCESS
├── WORKSPACE
├── SCHEDULER
├── MANIFEST
├── STORAGE
└── REPORTING
```

Suggested classifications:

| Observation | Initial classification |
|---|---|
| Candidate rejects valid C23 source | Possible frontend/conformance defect |
| Candidate accepts invalid source | Possible constraint/semantic defect |
| Defined program has incorrect output | Possible code-generation or optimization defect |
| Compiler terminates by signal | Compiler crash |
| Compiler exceeds compile timeout | Compiler timeout or hang |
| Only an optimized configuration differs | Possible optimization regression |
| GCC and Clang disagree | Reference disagreement; unresolved until investigated |
| Harness cannot create a process or workspace | Infrastructure failure |

### Reduction interface

The reducer should accept a predicate that answers whether a candidate source still reproduces the target failure.

```c
typedef struct {
    bool (*accept)(const char *candidate_source, void *context);
    void *context;
} ReductionPredicate;

bool reduce_testcase(
    const char *input_path,
    const char *output_path,
    const ReductionPredicate *predicate
);
```

Start with token- or text-based delta debugging. An AST-aware reducer can be added later by using the compiler's parser through a separate adapter, without making the general test runner depend on compiler internals.

Reduction requirements:

- Preserve the original testcase unchanged.
- Preserve the exact reproduction configuration.
- Verify the failure predicate after each accepted reduction.
- Record the minimizer version and reduction log.
- Keep both original and minimized source.
- Never promote an unresolved differential mismatch to a confirmed regression solely because it minimized successfully.

## 14. Results and artifact storage

A lightweight initial storage model is an append-only JSONL stream for run results plus a filesystem artifact directory for complete failure records. The storage API should allow a database backend later without changing the runner.

```text
artifacts/
├── runs/
│   └── <run-id>/
│       ├── run.json
│       ├── results.jsonl
│       └── jobs/
│           └── <job-id>/
│               ├── command.json
│               ├── stdout.txt
│               ├── stderr.txt
│               └── process.json
├── failures/
│   └── <failure-id>/
│       ├── original.c
│       ├── minimized.c
│       ├── failure.json
│       ├── candidate.log
│       ├── gcc.log
│       └── clang.log
├── regressions/
│   ├── frontend/
│   ├── semantic/
│   ├── codegen/
│   ├── optimizer/
│   └── runtime/
└── reports/
```

Example result record:

```json
{
  "run_id": "run-000001",
  "job_id": "job-000018",
  "test_id": "c23.constexpr.basic",
  "compiler": "candidate",
  "compiler_revision": "abc123",
  "optimization": "O2",
  "status": "PASS",
  "compiler_exit_code": 0,
  "program_exit_code": 0,
  "duration_ms": 14
}
```

Example failure record:

```json
{
  "failure_id": "differential-000042",
  "test_id": "fuzz.seed.91827",
  "category": "optimization",
  "candidate_compiler": "candidate",
  "optimization": "O3",
  "reference_observation": "disagreement",
  "confirmed": false,
  "minimized": false,
  "generator": "csmith",
  "seed": 91827
}
```

The `confirmed` field distinguishes a reported observation from a verified compiler defect.

### Provenance

Every run should record:

- Repository commit and working-tree state.
- Candidate compiler revision and executable hash where practical.
- GCC and Clang versions and executable paths.
- Host operating system and architecture.
- Test corpus revision and imported-suite provenance.
- Generator versions, seeds, and arguments.
- Complete compile and execution arguments.
- Relevant environment variables and runtime configuration.
- Harness version.

A failure record without enough provenance to reproduce it is incomplete.

## 15. Self-hosting validation

The harness is written in C23 and should eventually be compiled by the candidate compiler. Its initial bootstrap can use GCC or Clang; self-hosting is a validation property, not a requirement for the first bootstrap binary.

Use three distinct builds:

```text
Stage 0: GCC or Clang builds the C23 test harness.
         Output: ctest-stage0

Stage 1: Candidate compiler builds the same harness.
         Output: ctest-stage1

Stage 2: Stage-1 harness/compiler toolchain rebuilds the harness.
         Output: ctest-stage2
```

The exact stage-2 compiler invocation depends on the compiler's bootstrap model. Record which compiler executable built each artifact; do not infer it from the stage name alone.

Compare the stage binaries by running the same harness self-tests and compiler validation selections. Bit-for-bit binary equality is a separate reproducible-build property and should not be assumed.

The harness self-test suite should cover:

- Manifest parsing and validation.
- Argument-vector construction.
- Process spawn errors and normal exits.
- Timeout and child-process cleanup.
- stdout/stderr capture and truncation.
- Workspace creation and cleanup.
- Scheduler dependency handling.
- Differential comparison rules.
- JSONL escaping and serialization.
- Failure preservation and replay.
- Reducer predicate stability.

## 16. CLI contract

The primary executable is `ctest`.

```text
ctest list [filters]
ctest discover [paths]
ctest run --suite <name> [options]
ctest diff --suite <name> [options]
ctest fuzz --generator <name> [options]
ctest replay --failure <failure-id>
ctest reduce --failure <failure-id>
ctest report --format <terminal|json|junit>
```

Examples:

```sh
# Run the C23 conformance corpus.
ctest run --suite c23

# Run historical regressions.
ctest run --suite regression

# Compare candidate, GCC, and Clang.
ctest diff --suite c23

# Focus on one C23 feature.
ctest run --category bitint

# Run a selected optimization configuration.
ctest diff --suite csmith --opt O3

# Replay a recorded failure.
ctest replay --failure differential-000042

# Run with bounded concurrency and a fixed seed.
ctest fuzz --generator csmith --iterations 10000 --seed 91827 --jobs 4

# Emit CI-compatible output.
ctest report --format junit
```

### Exit codes

| Code | Meaning |
|---:|---|
| `0` | All applicable tests passed |
| `1` | One or more test failures |
| `2` | Invalid command-line options or configuration |
| `3` | Test infrastructure failure |
| `4` | Validation incomplete or unresolved results present, according to configured policy |

The CLI should distinguish a failing test from a broken harness so CI can respond correctly.

## 17. Reporting and metrics

The reporting layer reads stored results and does not rerun tests.

Output formats:

- Terminal summary for local development.
- JSON for structured run summaries.
- JSONL for individual job results.
- JUnit XML for CI ingestion.
- Markdown for reviewable validation reports.

Track at least:

| Metric | Meaning |
|---|---|
| Tests executed | Number of completed test cases/jobs, reported separately |
| Applicable pass rate | Passes divided by tests eligible for that measurement |
| C23 feature coverage | Requirements/features with mapped tests and recorded outcomes |
| Differential agreement | Agreement among eligible defined-behavior observations |
| Confirmed miscompilations | Defects verified against the language requirements or another reliable oracle |
| Unresolved mismatches | Disagreements that have not been resolved |
| Compiler crash rate | Compiler crashes per relevant execution count |
| Timeout count | Compiler/program timeouts, reported separately |
| Regression count | Previously fixed issues detected again |
| Fuzz throughput | Generated and executed programs over time |
| Unique failures | Deduplicated failure signatures, not raw failure occurrences |

Never present raw differential agreement as a compiler correctness percentage. Agreement is evidence, not proof. Keep test pass rate, feature coverage, and confirmed defect counts separate.

## 18. Native test execution profiles

Profiles select test volume and duration; they do not change test semantics.

| Profile | Typical contents |
|---|---|
| Commit | Harness unit tests, core C23 smoke tests, and all known regressions |
| Full | Full curated C23 corpus, differential tests, imported suites selected for compatibility, and sanitizer-enabled tests where available |
| Fuzz | Time-bounded Csmith, YARPGen, EMI, and custom-generator campaigns |

A profile should state exactly which suites, compiler versions, optimization levels, and limits it selected. Skipped or unsupported tests must appear in the report.

## 19. Correctness and reliability invariants

1. **No shell interpolation:** all child processes are started with explicit argument vectors.
2. **No unbounded execution:** every compiler and test program has a timeout and resource policy.
3. **No result ambiguity:** compiler exit status and program exit status are separate fields.
4. **No silent skips:** unsupported or inapplicable tests are recorded with reasons.
5. **No false oracle certainty:** GCC/Clang disagreement is unresolved until semantics are checked.
6. **No UB-based verdicts:** runtime differences from undefined behavior are not treated as proof of miscompilation.
7. **No artifact loss:** original failing inputs and reproduction metadata are preserved before reduction.
8. **No compiler-internal dependency:** the harness remains usable across frontend, optimizer, and backend refactors.
9. **No framework blind spot:** the harness has its own unit and integration tests.
10. **No hidden configuration:** compiler versions, flags, seeds, host details, and test revisions are recorded.

## 20. External suite roles

The listed suites serve different purposes and should retain distinct labels in reports. They are not all C23 conformance suites.

| Suite/project | Intended role in this framework | Qualification |
|---|---|---|
| Csmith | Randomized differential testing | Use generated programs with the generator's defined-behavior guarantees |
| YARPGen | Optimization and code-generation testing | Check generated-program assumptions and target constraints |
| stdtests | Standard-oriented test corpus | Audit exact test coverage and expected results before counting as C23 conformance |
| c-testsuite | C behavior and compiler regression tests | Classify each test's language version and expected behavior |
| GCC testsuite | GCC frontend, optimizer, and target regression corpus | Import selectively; GCC-specific directives and expectations need adapters |
| Clang tests | Clang frontend and diagnostic corpus | Import selectively; lit/FileCheck directives need compatible handling |
| Compiler-RT tests | Runtime, sanitizer, and compiler-rt validation | Some tests require runtime components or build infrastructure not supplied by the harness |
| glibc tests | C library and ABI integration | Not a pure compiler-conformance suite; environment and libc configuration matter |
| Newlib tests | C library and embedded-runtime integration | Native host applicability varies by test |
| NIST Juliet 1.3 | Security-oriented C/C++ weakness test cases | Not a C23 conformance suite; use for selected frontend/runtime/static-analysis scenarios |
| EMI | Optimization validation via equivalence-modulo-input | Treat transformation preconditions as part of the test metadata |
| Clang fuzzing corpus/tools | Frontend robustness and fuzzing inputs | Preserve provenance and adapt harness-specific invocation |
| Quest, Orange3, Reify | Additional candidate test sources | Verify project identity, maintenance state, license, and test semantics before integrating |

For imported suites, preserve upstream licensing and attribution. Do not count a suite's total number of tests as C23 coverage without auditing its language version, applicability, and oracle quality.

---

## Summary

The testing system is an in-tree C23 application with a platform boundary for native operating-system services. Its central interfaces are the test manifest, compiler adapter, process runner, job scheduler, result model, differential oracle, failure store, and reporter.

The candidate compiler, GCC, and Clang are treated as independently configured compiler programs. Their results are compared only where the test's semantic assumptions permit comparison. All executions are bounded and reproducible; unresolved disagreements remain unresolved until investigated; confirmed defects become permanent regression tests.
