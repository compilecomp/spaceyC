# spaceyC — Integrated v0.6 Design Specification Amendments

**Document:** `spaceyC Design Specification`  
**Version:** 0.6  
**Status:** Integrated architectural revision for target-described allocation, online instruction selection, aggressive incrementality, and the `reggolloc` linker  
**Implementation language:** C23  
**Initial host:** Linux x86-64  
**Initial target:** x86-64 System V ABI, ELF64  
**Assembler output:** GNU assembler, Intel syntax  
**Memory objective:** structurally small working state, measured rather than hard-capped

> **Integration note:** This file defines the normative v0.6 replacements and additions to the supplied v0.5 specification. Sections not reproduced here remain unchanged from v0.5. Where this document explicitly replaces an existing paragraph or section, the v0.6 text takes precedence. This is an integrated change set, not a claim that the unchanged v0.5 chapters have been reproduced in this file.

---

# 0. Purpose and design contract — v0.6 replacement text

spaceyC is a C compiler designed around extremely low compiler memory usage, direct target-code generation, and aggressive incrementality. It is intended to be self-hosted. Its implementation is written in C23 and, after the required language subset is implemented, spaceyC must compile its own source.

The central constraints are:

1. **No AST.** The parser does not construct or retain an abstract syntax tree.
2. **No architecture-neutral IR.** The compiler does not construct an architecture-neutral intermediate representation of the program.
3. **Direct target emission.** Parsing and semantic analysis select concrete target instructions as soon as enough semantic and operand information is available.
4. **One canonical instruction stream.** Each function has one serialized stream of concrete target instructions. Optimizers modify that stream in place. The compiler does not keep pre- and post-optimization code copies.
5. **Memory proportional to actual need.** Whole-program and whole-function RAM structures are avoided. Temporary storage grows only when the input or an enabled algorithm genuinely requires it.
6. **Small-state algorithms.** Passes use working state independent of source, function, or instruction count wherever the algorithm permits. Required semantic state may grow with actual input complexity and is stored in explicitly owned arenas or disk-backed structures.
7. **Measured memory objective.** The initial optimizer and linker target small working sets, commonly in the KiB range for ordinary workloads. This is an engineering objective, never a hard byte ceiling or correctness condition.
8. **No unnecessary optimizer history.** The initial optimizer does not build SSA, register-version chains, def-use chains, whole-function instruction arrays, or multiple live code versions.
9. **Target-described resource allocation.** Generic register allocation and instruction selection contain no hardcoded architectural register names, candidate lists, register priorities, register counts, alias assumptions, or ABI assumptions. Target facts come from versioned target descriptions.
10. **Online instruction selection.** Instruction selection occurs during expression reduction. It does not retain expression trees, instruction-selection DAGs, candidate instruction sequences, or dynamic-programming tables.
11. **No duplicated ownership state.** The live expression-value descriptors are the authoritative records of temporary-value locations. The baseline register allocator does not maintain a second register-ownership table.
12. **Arena-owned dynamic memory.** Dynamic compiler-owned memory is acquired through `scstd` arenas or explicitly specified disk-backed stores. Individual object deallocation is prohibited for arena-owned objects.
13. **Automatic region reuse.** Scratch memory is rewound or reset at explicit lifetime boundaries. Arena blocks and reusable buffers are reused before requesting new storage from the operating system.
14. **Aggressive incrementality.** Every subsystem supports streaming processing and, where meaningful, reuse of unchanged results. Each subsystem defines independently committable units, dependency identities, invalidation rules, and transactional publication behavior.
15. **Disk-backed persistent state.** Persistent incremental databases, large indexes, linker metadata, and input-proportional analysis tables are not loaded in full into RAM.
16. **Conservative invalidation.** Cached results are reused only when all dependencies and configuration identities are verified. Missing or uncertain dependency information causes a conservative rebuild of the affected larger unit.
17. **Graceful optional-resource failure.** Optional optimization and optional cache acceleration may be skipped when required workspace or temporary storage cannot be acquired. Required parsing, semantic analysis, code generation, and linking must fail cleanly rather than truncate state or miscompile.
18. **No hidden allocation.** Compiler code must not call general-purpose heap APIs or use unreviewed library routines that may allocate internally.
19. **Transactional outputs.** Failed builds and links never publish partial or mixed-version outputs. The last successfully published artifact remains intact until a complete replacement is validated.
20. **Proof-oriented correctness.** Optimizations, instruction-selection rules, allocator constraints, and linker transformations require explicit preconditions and formal or mechanically checked correctness arguments appropriate to their semantic scope.

The phrase *no IR* means no second, architecture-neutral representation of the program. It does not prohibit compact semantic metadata, parser state, type descriptors, symbol records, target-description tables, incremental dependency records, or records for actual target instructions. The concrete instruction stream is the target program being emitted, not a machine-independent IR.

## 0.2 Scope of v0.6

Version 0.6 retains the v0.5 C23-subset, arena, preprocessor, fixup, spool, DCE, escape-analysis, and Lean-verification contracts, while adding:

- target-described online register allocation;
- single-pass, reduction-time instruction selection;
- explicit separation of target facts, generic algorithms, and optimization policy;
- streaming and change incrementality across the compiler pipeline;
- persistent, disk-backed dependency and artifact metadata;
- incremental object ingestion, symbol resolution, relocation tracking, and transactional linking in `reggolloc`;
- a separate low-memory ELF64 static linker executable named `reggolloc`.

This remains a staged implementation specification, not a claim of complete C23, ELF, ABI, or GNU-linker compatibility. Unsupported language, target, relocation, object-format, and linker features must be diagnosed explicitly.

## 0.3 Corrections and superseding decisions

The v0.5 corrections remain in force. Add the following v0.6 decisions:

20. Register allocation is target-described. Generic allocator code MUST NOT contain hardcoded architectural register names, candidate lists, priority orders, register counts, register-class membership, alias rules, or ABI assumptions. The active target description is authoritative.
21. Online instruction selection occurs during expression reduction and emits concrete target instructions directly. It MUST NOT construct or retain expression trees, instruction-selection trees/DAGs, candidate sequences, or dynamic-programming tables.
22. The active expression-value descriptors are the authoritative record of temporary-value locations. A separate register-ownership table MUST NOT duplicate that state in the baseline allocator.
23. Register discovery and conflict checking use target-described resource relationships and currently live value descriptors. The baseline algorithm may trade scan time for lower auxiliary memory.
24. Target-description, instruction-rule, instruction-effect, ABI, and allocation-cost versions are part of incremental cache identity. Changes invalidate all artifacts whose results depend on the changed metadata.
25. Every subsystem distinguishes streaming incrementality from change incrementality. Streaming alone does not satisfy the v0.6 incremental contract.
26. Incremental artifacts are reused only after verifying their complete source, dependency, compiler, target, ABI, mode, and relevant tool-version identities.
27. The persistent build database and linker indexes are disk-backed. They MUST NOT require an in-RAM representation proportional to the entire project.
28. The initial register allocator is online and descriptor-driven. It does not build an interference graph, whole-function register-allocation plan, or virtual-register chain.
29. `reggolloc` is a separate executable sharing `scstd`. The initial linker profile is ELF64 x86-64 static non-PIE linking for supported relocatable objects; dynamic linking and general GNU linker compatibility are later work.
30. A full relink or recompilation is an acceptable conservative fallback when an incremental dependency or layout update cannot be proven safe. Incorrect incremental reuse is forbidden.

## 0.4 Change summary

The v0.6 revision removes the v0.5 fixed register candidate/ownership strategy and replaces it with target-described resource allocation over the existing live value descriptors. It adds online instruction selection, which chooses and emits concrete instructions at expression reductions. It also establishes a persistent dependency model for aggressive incremental compilation and introduces `reggolloc` as a disk-backed static ELF linker. The v0.5 material not explicitly replaced remains normative.

---

# 2.4 Immediate expression emission — integrated clarifications

Retain the v0.5 `SC_Value` representation:

```c
typedef enum {
    SC_LOC_IMMEDIATE,
    SC_LOC_REGISTER,
    SC_LOC_STACK,
    SC_LOC_MEMORY
} SC_LocationKind;

typedef struct {
    uint32_t type_id;
    int32_t  location;
    uint32_t escape_value_node;
    uint32_t object_node;
    uint8_t  kind;
    uint8_t  flags;
    uint16_t reserved;
} SC_Value;
```

The following rules are normative:

- When `kind == SC_LOC_REGISTER`, `location` identifies a register view using an ID defined by the active target description. It MUST NOT encode an architectural register name or rely on a generic compiler enum whose values are specific to x86-64.
- When `kind == SC_LOC_STACK`, `location` identifies a compiler-managed stack/frame location according to the active function-frame representation.
- Other location kinds follow their documented compiler- and target-specific representations.
- The active expression-value stack contains the authoritative mutable descriptors for live temporary values. The allocator updates the owning descriptor in place when a value changes location, including after spill or reload.
- Code MUST NOT retain raw pointers into a growable expression-value stack across an operation that may grow or relocate it. Such references are reacquired by stable stack index or another validated handle.
- A logical live value has exactly one authoritative mutable location descriptor. Copying a descriptor does not create a second independently mutable owner. Other structures retain a handle to the authoritative descriptor when they need to refer to it.
- A selector or allocator may add compact fields to `SC_Value` when required by implemented language or target features. Such fields describe the value itself; they MUST NOT become a duplicate register-occupancy database.
- A value descriptor's lifetime and identity are explicit. Reuse of a descriptor slot after the value dies must invalidate prior handles or advance a generation field so stale references cannot silently identify a new value.

The existing immediate-emission examples remain in force. Expression reductions select and emit concrete target instructions; `&&`, `||`, and `?:` preserve short-circuit and conditional semantics; lvalue descriptors defer loads/stores until required; and constant expressions are evaluated according to C rules rather than retained as syntax trees.

---

# 3. Compiler architecture and ownership — v0.6 replacements

## 3.1 Pipeline

The v0.6 compiler pipeline is:

```text
source files + previous build database
          |
          v
source identity / dependency validation
          |
          v
streaming preprocessor <---- cached preprocessing units
          |
          v
lexer token stream / bounded ring
          |
          v
streaming parser + semantic checks
          |                         \
          |                          -> persistent declarations, types,
          |                              symbols, and dependency records
          v
online instruction selection <---- target rule description
          |                         \
          |                          -> target-described resource allocator
          v
concrete target instruction emission
          |
          v
single canonical per-function instruction spool
          |
          v
fixup / label / frame finalization
          |
          v
incremental peephole and DCE
          |
          v
function artifact commit / cache update
          |
          v
assembly or object writer
          |
          +--> assembler --> ELF object --> reggolloc --> executable
```

There is no AST or architecture-neutral IR between parsing and instruction emission. Reusable cached function artifacts are concrete target artifacts with explicit target and dependency identities; they are not an alternate source-level representation.

A function spool remains the sole canonical stream for that function during compilation. A cached finalized function artifact may be reused as an immutable prior build result when its complete cache key matches. When a changed function is rebuilt, its new canonical spool replaces the old cached artifact transactionally; old and new complete program versions are not simultaneously retained as active optimizer streams.

## 3.2 Subsystem boundaries

Use the v0.5 subsystem table with these v0.6 changes:

| Module | Responsibility | Must not own |
|---|---|---|
| `target` | Load/query target description, register resources, ABI, instruction constraints and costs | Handwritten assumptions duplicated across generic algorithms |
| `instruction_select` | Match semantic reductions to legal target rules and emit concrete instructions | AST, expression DAG, candidate-sequence list, DP table |
| `register_alloc` | Find legal target resources by scanning live value descriptors; spill/reload on demand | Duplicate ownership table, hardcoded register pool, interference graph |
| `incremental` | Dependency identities, cache validation, invalidation, transactional unit commits | Whole-project in-RAM dependency graph or cache |
| `assembly` | Spool records, final text/object formatting | Duplicated function code streams |
| `reggolloc` | ELF input, section/symbol/relocation processing, static ELF output | Whole-input or whole-symbol-table RAM images |

All other v0.5 module responsibilities remain unchanged.

## 3.8 Incremental unit ownership

Add the following ownership rule:

Every independently reusable processing unit has a stable identity, an input fingerprint, a dependency fingerprint, a result fingerprint, a format/version identifier, and an explicit commit state. The unit's temporary state is owned by the shortest-lived arena or disk-backed transaction that covers its processing. A unit is visible to future build invocations only after its result and dependency metadata are committed together.

The unit hierarchy is not required to be represented as a single in-memory graph. Dependency edges are appended to a disk-backed index and traversed through bounded sequential or indexed reads.

---

# 5. Direct target instruction emission — v0.6 additions

The v0.5 instruction record, spool header, instruction-effect model, output syntax, frame layout, and fixup contracts remain in force, subject to the following clarifications:

- In `SC_Operand`, a register operand's `reg` field is a target-local register-view identifier. Its meaning is defined by the selected target-description version.
- The generic instruction spool does not assume that a register ID is a physical register number with universal meaning. Target-local IDs are interpreted only with the matching target identity and spool version.
- Instruction records remain concrete target instructions. The selector may not emit architecture-neutral pseudo-operations into the canonical spool.
- Any change to the target instruction encoding model, record interpretation, target-local register IDs, instruction effects, or selection rules increments the relevant format/rule version and invalidates dependent caches.

## 5.4 Function frames and local-slot reuse — replacement clarification

The v0.5 frame and lifetime rules remain in force. Replace the final two sentences of the initial register-strategy paragraph with:

> Register and resource reservations, caller/callee preservation, register classes, and call-clobber rules are supplied by the target description and selected ABI. The generic allocator MUST NOT hardcode a preferred register list or assume a fixed set of reserved registers. The target description identifies resources that are unavailable or have special costs under the active ABI. The frame-slot allocator remains the authority for spill-slot allocation and reuse.

## 5.5 Target-described online register allocation

### 5.5.1 Design objective

Register allocation MUST be generic and driven by an explicit target description. The allocator MUST NOT contain hardcoded architectural register names, candidate lists, priority orders, register counts, register-class membership, alias rules, or calling-convention assumptions.

The target description is the authoritative source of machine-resource facts. The generic allocator interprets that description and operates on currently live expression-value descriptors.

The baseline allocator MUST NOT maintain a separate register-ownership table. Live expression-value descriptors are the authoritative record of which temporary values occupy which locations. Register occupancy is derived by scanning those descriptors and consulting target-defined resource relationships.

This is an online allocator, not a whole-function graph-coloring allocator. It does not construct an interference graph, assign virtual registers to every expression, or retain allocation plans.

### 5.5.2 Target-defined register resources

Each target description defines, as applicable:

- Register views and stable target-local IDs.
- Register classes and class membership.
- Physical resource identities and overlap relationships between register views.
- Supported widths, subregister views, and legal alias combinations.
- Instruction-specific fixed-register, tied-operand, early-clobber, and other operand constraints.
- Caller-saved and callee-saved resources under the selected ABI.
- Resources reserved by the ABI, runtime, platform, or selected code-generation mode.
- Spill representation, size, alignment, and reload requirements for each allocatable value class.
- Target-specific allocation and spill costs.

Descriptions may be generated from declarative files and compiled into immutable tables. Their size is a property of the target, not the source program. Generic allocator code queries this metadata; it MUST NOT duplicate it in handwritten conditionals.

Register aliases are modeled through target-defined resource overlap. The generic allocator must not assume x86-style subregisters, a fixed number of GPRs, a particular naming scheme, or one flat register file. For partial register views, the description must distinguish overlapping and non-overlapping resources precisely enough to prevent incompatible simultaneous assignments.

Allocation-resource overlap and instruction semantic effects are related but distinct metadata. The former constrains simultaneous allocation; the latter describes architectural state changes and is used by the optimizer and correctness model.

### 5.5.3 Register discovery

When an instruction-selection rule requires a register resource, the allocator:

1. Obtains the legal register class and operand constraints from the selected instruction rule and target description.
2. Enumerates target-described candidates in the required class. Enumeration order is not an architectural priority unless target cost metadata explicitly says so.
3. Checks each candidate against current instruction constraints.
4. Scans active live `SC_Value` descriptors and determines whether the candidate's resource footprint conflicts with a value that must remain resident.
5. Evaluates legal candidates using the target-defined allocation cost model.
6. Retains only the current candidate and current best candidate while scanning.
7. Returns the best legal candidate or reports that no currently available candidate exists.

The baseline algorithm MUST NOT allocate a candidate array, occupancy bitmap, register-owner array, or alternative allocation-plan list. Its auxiliary selection state consists only of the current candidate, current best candidate, and scalar data required to evaluate the current rule and cost.

A straightforward implementation may take `O(R * V)` time for a request, where `R` is the number of target-described candidates in the required class and `V` is the number of currently live value descriptors. This is an intentional baseline space/time trade-off. Optional acceleration may reduce repeated scans, but it must not become a correctness dependency or independent source of truth.

### 5.5.4 Resource conflicts and live values

A candidate conflicts with a live value when their target-described physical resource footprints overlap in a way that prevents the required simultaneous use.

The target description defines resource overlap. The allocator MUST NOT infer aliases from names, numerical ID adjacency, assumed widths, or architecture-specific rules embedded in generic code.

Only live values that must remain available at the current emission point constrain allocation. Consumed values are released from the active value stack as soon as the parent operation no longer needs them. Values located in memory, on the stack, or as immediates do not occupy register resources unless the target description explicitly specifies otherwise.

Before emitting an instruction, the selector and allocator account for simultaneous operand requirements, tied operands, implicit operands, fixed-register constraints, early clobbers, and clobbers. Incompatible operands MUST NOT be assigned overlapping resources merely because their register-view IDs differ.

### 5.5.5 Demand-driven spilling

Spilling occurs only when the current instruction's constraints cannot be satisfied by an available legal register candidate and a live value can safely be moved to another location.

The allocator MUST NOT impose a predetermined spill count, a fixed number of spill slots, or an arbitrary register-pressure threshold.

For each eligible live value that could release a conflicting resource, the allocator evaluates target-defined spill cost and the value's current representation. The baseline implementation retains only the best victim seen so far; it does not build a victim list.

A spill operation:

1. Confirms that the value is spillable at this point and moving it preserves evaluation and sequencing semantics.
2. Obtains a compatible frame slot using the existing frame-slot allocator, respecting size and alignment.
3. Emits the target-defined store or spill sequence.
4. Updates the authoritative `SC_Value` descriptor in place to identify the new location.
5. Makes the released resource available for the pending instruction.
6. Reuses the spill slot after the value's lifetime ends, subject to object-lifetime and frame-slot rules.

Reloading occurs when a later operation requires the spilled value in a register. Reload selection uses the same target-described allocator. A spilled value may remain in memory when the target instruction form legally consumes it; the selector must not add a reload without a requirement.

If no legal allocation or spill sequence exists, compilation reports a controlled unsupported-constraint or resource diagnostic. It MUST NOT silently select an illegal assignment or corrupt a live value.

### 5.5.6 Allocation costs

The target description supplies allocation costs and preferences used to compare legal candidates and spill victims. Costs may include:

- Required moves or conversions.
- Register-class restrictions and instruction encoding constraints.
- Whether the value is already in a compatible location.
- Expected spill and reload traffic.
- ABI preservation costs, including saves and restores when required.
- Target-specific instruction, latency, throughput, or resource costs.

Correctness constraints take precedence over every cost. The generic allocator does not prescribe a universal register priority order. A target may describe deterministic tie-breaking, but that ordering belongs to target metadata and is versioned with it.

The initial implementation may use a simple deterministic cost model. It MUST NOT claim globally optimal allocation. A later allocator may use more sophisticated heuristics, but it must preserve the target-description boundary and memory-ownership rules.

### 5.5.7 Memory complexity

The baseline allocator introduces no additional data structure whose size grows with the number of architectural register views or active values. It scans target metadata and existing active value descriptors using a constant number of scalar temporaries.

Excluding the target description and parser's already-required active expression-value stack, additional allocator workspace is `O(1)` with respect to `R` and `V`.

This does not make total compiler memory constant. The expression stack, semantic values, frame-slot records, and emitted instruction spool have separately specified storage requirements. The allocator simply does not duplicate live-value or register-occupancy state.

An optional occupancy cache may be added only after measurement. It must be discardable and reconstructible from target metadata and authoritative live descriptors. It must not become an independent source of truth.

### 5.5.8 Correctness requirements

The allocator MUST preserve:

- Every value live at the current emission point.
- Exact target register-view and resource-overlap constraints.
- Instruction-specific operand constraints and implicit operands.
- ABI caller/callee preservation and call-clobber behavior.
- Stack alignment and spill-slot alignment.
- C evaluation and sequencing semantics.
- Exact instruction effects, including partial-register writes and flags.

Target resource descriptions, instruction constraints, ABI descriptions, and effect metadata must be cross-checked. An instruction is not selectable if its operand constraints cannot be represented by the allocator or if the effects needed for correctness checks are unknown.

## 5.6 Online instruction selection

### 5.6.1 Design objective

Instruction selection runs during expression parsing, when an operator reduction has enough semantic and operand information to select a legal target sequence. The initial selector is single-pass and reduction-time. It emits concrete target instructions directly into the canonical instruction spool.

It MUST NOT construct or retain:

- An AST or expression tree for instruction selection.
- An instruction-selection tree or DAG.
- A whole-expression or whole-function candidate sequence.
- Alternative instruction plans.
- A dynamic-programming cost table.
- A per-expression list of candidate rules or instructions.

The selector may inspect immutable target rule metadata and compact operands supplied by the parser. It retains only the current rule, the current best legal rule where needed, and scalar state required to emit the selected sequence.

### 5.6.2 Rule description

Instruction-selection rules are defined declaratively and generate target-specific rule tables. Each rule identifies:

- Source operation and supported semantic type class.
- Accepted operand locations and widths.
- Immediate-value and encoding constraints.
- Required register classes and instruction-specific register constraints.
- Tied operands, implicit operands, early clobbers, and clobbers.
- Legal memory operand forms.
- Concrete target instruction emission recipe.
- Result location and value semantics.
- Exact effects from the canonical instruction-effect definition.
- Target-defined cost description and deterministic tie-break identity.

Rule definitions must not duplicate instruction semantics. Effects come from the canonical effect metadata.

### 5.6.3 Selection procedure

For each expression reduction:

1. Receive the operator, semantic type, operand descriptors, and sequencing constraints.
2. Enumerate applicable rules from generated target rule metadata.
3. Check each rule's semantic, type, operand, encoding, and machine-resource preconditions.
4. Retain only the best legal rule according to target-defined costs.
5. Request required resources from the generic allocator in §5.5.
6. Perform required legalization using explicitly described target rules.
7. Emit concrete instruction records directly to the canonical spool.
8. Update or consume operand descriptors according to the rule's value semantics.
9. Return one compact result descriptor.

The selector does not retain rejected candidates. If no rule is legal, it invokes a specified legalization fallback or emits a diagnostic. It MUST NOT guess at instruction semantics.

### 5.6.4 Cost ordering

Rule costs are target-defined. Semantic, ABI, encoding, and resource constraints are legality conditions, not costs that can be traded away.

A target may rank legal rules using instruction count, encoded size, resource pressure, spill/reload cost, latency, throughput, power, or other documented properties. The initial x86-64 target may use a simple deterministic ordering. The generic selector MUST NOT hardcode x86-specific priorities.

Online selection is not claimed to produce globally optimal machine code. It minimizes retained selection state and permits immediate emission. Any future multi-pass or replay-based selector remains optional and MUST NOT require an AST, IR, or whole-expression candidate table.

### 5.6.5 Evaluation order

Instruction selection MUST NOT reorder expression evaluation unless the C abstract-machine rules permit that reordering and the transformation has a separate correctness argument.

For noncommutative operations, operand identity and order are preserved. Register allocation or instruction cost MUST NOT reverse subtraction, division, shifts, comparisons, pointer operations, or other order-sensitive operations.

The parser and semantic layer determine sequencing legality. The selector consumes that decision; it does not invent a new evaluation order to reduce register pressure.

### 5.6.6 Legalization

If an operation cannot be represented directly by one target instruction, a rule may describe a short concrete legalization sequence. For example, when a target has no memory-to-memory form, a scratch register may be acquired through §5.5 and used for an explicit load/store sequence.

Legalization sequences are target-described, effect-checked, and emitted directly. They do not create a retained virtual instruction list.

### 5.6.7 Failure behavior

Required selector metadata and any required workspace must be available before the rule begins mutating the canonical spool. If no supported rule can implement the operation, emit a diagnostic. Optional optimization may be skipped under its existing failure rules; required instruction selection may not silently skip semantic work.

---

# 6. Optimizer — v0.6 target-description and incrementality clarifications

The v0.5 optimizer memory objective, adaptive workspace behavior, peephole rules, DCE algorithms, CFG metadata, and escape-analysis contracts remain in force.

Replace the phrase **“fixed architectural GPR/flag liveness state”** in the optimizer memory summary with:

> A target-defined machine-state liveness representation for the currently supported instruction subset. For the initial x86-64 integer DCE implementation this is the specified sixteen GPR bit masks plus the supported arithmetic flags. Other targets or expanded machine-state models provide their own state description; generic allocator code does not assume this x86-64 representation.

Add §6.6:

## 6.6 Incremental optimizer execution

Optimization is incremental at the narrowest unit for which the pass has a sound dependency model.

- Peephole passes operate on changed instruction windows within a changed function spool. A cached unchanged function does not rerun peephole optimization when the exact function artifact key remains valid.
- Local DCE operates on affected basic blocks. A block is reprocessed when its instruction sequence, entry/exit contract, relevant target effects, or required predecessor/successor assumptions change.
- Cross-block DCE invalidates changed block summaries and all fixed-point results whose dependency closure includes those summaries. The baseline may conservatively recompute the entire function's on-disk fixed point when fine-grained invalidation is more expensive or cannot be proven correct.
- Escape analysis rebuilds changed function-local components. A changed function summary invalidates direct callers whose summary constraints depend on it; summary propagation continues until the monotone fixed point stabilizes.
- A changed target-description or instruction-effect version invalidates every cached optimizer result whose proof/effect interpretation depends on it.
- Every cached optimization result includes the input spool fingerprint, pass version, target/effect version, and relevant configuration fingerprint.

Incremental optimizer state is a cache, not semantic authority. If the cache is missing, corrupt, stale, or uncertain, recompute from the canonical instruction spool. Cache failure may cost time but must not change generated program semantics.

---

# 9. Lean verification plan — v0.6 additions

The v0.5 Lean plan remains in force. Add the following modules to the project layout:

```text
proof/SpaceyC/
    TargetDescription.lean
    RegisterResources.lean
    OnlineAllocation.lean
    InstructionSelection.lean
    IncrementalIdentity.lean
    IncrementalInvalidation.lean
    LinkerELF.lean
    LinkerRelocation.lean
```

## 9.11 Target-description soundness

Model target register views, resource identities, overlap, register classes, operand constraints, ABI reservations, and spill representations as declarative data.

Required properties include:

- Every register-view ID used by a target rule is defined by the matching target description.
- Every overlap relation used by allocation is sound with respect to the target's physical resource model.
- Register views that conflict cannot be simultaneously assigned to incompatible live values.
- Instruction constraints are satisfied by every allocation returned by the allocator.
- Target metadata version mismatch prevents cached allocation or code-generation results from being accepted.

A target-description generator must emit machine-readable tables consumed by C and Lean models. Generated artifacts must be reproducible and checked in CI. The proof model must distinguish allocation-resource overlap from instruction semantic effects.

## 9.12 Online allocation correctness

Model the active value descriptors as the authoritative set of live temporary values and their current locations.

Prove or mechanically establish:

1. Candidate selection returns only a target-defined legal resource.
2. A selected resource does not conflict with another value that must remain resident.
3. Updating a value descriptor preserves the single-owner invariant.
4. Spilling preserves the value represented by the descriptor.
5. Reloading restores an equivalent value in a legal resource.
6. ABI-preserved and call-clobbered resources are handled according to target metadata.
7. No failure path silently drops or aliases a live value.
8. The selection algorithm's correctness does not depend on candidate enumeration order unless target cost metadata explicitly defines a tie-break.

The Lean model does not need to prove a globally optimal allocation. It must prove legality and value preservation for the chosen allocation.

## 9.13 Instruction-selection correctness

For every generated selection rule:

- Its source operation and type preconditions are explicit.
- Its operand constraints are represented in target metadata.
- Its emitted concrete instruction sequence implements the source operation under those preconditions.
- Its register, flag, memory, trapping, control-flow, and ABI effects agree with the canonical effect model.
- Its result descriptor denotes the computed source-language value.
- Its evaluation order is permitted by C sequencing rules.
- Any legalization sequence is itself modeled and proved or mechanically checked.

Generated C tables and Lean rule definitions must originate from one versioned declarative rule source. Differential execution tests compare selected sequences with a reference semantics for the supported operations.

## 9.14 Incremental validity and invalidation

Model artifacts as records with content identity, configuration identity, dependency identity, result identity, format version, and commit state.

Required properties:

- An artifact is reused only when all required identities match.
- A changed dependency invalidates every dependent cached result reachable through the recorded dependency relation.
- Missing dependency information causes conservative invalidation.
- Failed transactions do not publish new validity metadata.
- A cache miss or corrupt cache falls back to recomputation from authoritative inputs.
- Reuse and recomputation produce equivalent outputs for the same semantic inputs and configuration.

The implementation correspondence tests must include random dependency graphs, cache corruption, interrupted transactions, and changed transitive dependencies.

## 9.15 Linker verification

The linker model covers the supported ELF header/section/program-header subset, symbol binding rules as implemented, section layout, supported relocation formulas, relocation overflow, and output publication.

Required tests compare:

- Every supported relocation against an independent reference calculation.
- Section and segment layout against ELF structural constraints.
- Symbol-resolution behavior against the documented binding rules.
- Incremental and full-link results for identical inputs.
- Interrupted and failed links against the transactional-output invariant.

The Lean model does not prove Linux loader behavior or the correctness of all ELF extensions. Unsupported relocation or object features must be rejected.

---

# 10. CLI and build behavior — v0.6 additions

Retain all v0.5 options. Add the following options when their implementation milestones are complete:

| Option | Meaning |
|---|---|
| `--incremental` | Enable persistent incremental compilation; default may be enabled when a valid build directory is available |
| `--no-incremental` | Rebuild without reusing cached compilation results |
| `--build-dir=PATH` | Select the persistent build database directory |
| `--explain-invalidation` | Report why cached units were invalidated |
| `--verify-cache` | Validate cached records and dependencies before reuse |
| `--linker=reggolloc` | Select the project linker |
| `-fuse-ld=reggolloc` | Driver spelling for selecting the project linker |
| `--link-map=FILE` | Emit a link map using disk-backed output |

A cache option never changes C semantics, target ABI, or correctness requirements. `--no-incremental` must produce an artifact equivalent to a valid incremental build, modulo documented nondeterministic metadata.

The initial linker invocation is:

```sh
reggolloc --static --no-pie -o program main.o math.o runtime.o
```

The initial compiler-driver flow becomes:

```sh
spaceyc -std=spaceyc0 -O1 -c main.c -o main.o
reggolloc --static --no-pie -o program main.o
```

The v0.5 statement that the compiler does not implement a linker remains historically true for v0.5. In v0.6, `reggolloc` is a separately staged project component; hosted linking and dynamic linking remain outside its initial profile.

---

# 13. Repository layout — v0.6 integrated layout

Retain existing directories and add the following structure:

```text
spaceyc/
|
|-- DESIGN.md
|-- Makefile
|-- README.md
|
|-- scstd/
|   |-- ... existing scstd files ...
|
|-- targets/
|   |-- x86_64/
|   |   |-- target.json
|   |   |-- registers.def
|   |   |-- instructions.def
|   |   |-- constraints.def
|   |   |-- costs.def
|   |   |-- selection.def
|   |   `-- abi_sysv.def
|   `-- generated/
|       |-- target_tables.h
|       |-- selection_tables.h
|       `-- target_manifest.h
|
|-- src/
|   |-- ... existing compiler files ...
|   |-- target.c
|   |-- instruction_select.c
|   |-- register_alloc.c
|   |-- incremental.c
|   |-- build_database.c
|   `-- dependency_index.c
|
|-- reggolloc/
|   |-- main.c
|   |-- linker.h
|   |-- linker.c
|   |-- elf_reader.c
|   |-- input_spool.c
|   |-- section_index.c
|   |-- symbol_index.c
|   |-- symbol_sort.c
|   |-- symbol_resolve.c
|   |-- section_layout.c
|   |-- relocation_index.c
|   |-- relocation.c
|   |-- elf_writer.c
|   |-- incremental_link.c
|   `-- link_stats.c
|
|-- spec/
|   |-- x86_64-effects.tsv
|   |-- target-schema.json
|   `-- selection-rules/
|
|-- proof/
|   `-- SpaceyC/
|       |-- ... existing proof files ...
|       |-- TargetDescription.lean
|       |-- RegisterResources.lean
|       |-- OnlineAllocation.lean
|       |-- InstructionSelection.lean
|       |-- IncrementalIdentity.lean
|       |-- IncrementalInvalidation.lean
|       |-- LinkerELF.lean
|       `-- LinkerRelocation.lean
|
|-- build/                 # generated local database; normally ignored by VCS
|   |-- manifest
|   |-- journal
|   |-- indexes/
|   `-- artifacts/
|
|-- tests/
|   |-- ... existing test directories ...
|   |-- selection/
|   |-- register_alloc/
|   |-- incremental/
|   `-- linker/
|       |-- elf_validation/
|       |-- symbols/
|       |-- relocation/
|       |-- section_layout/
|       |-- incremental/
|       `-- output/
|
`-- scripts/
    |-- ... existing scripts ...
    |-- generate_target_tables.sh
    `-- verify_incremental_build.sh
```

The `build/` database is generated state, not source-controlled authority. It must be safely discardable and reconstructible from source files, target descriptions, tool versions, and build configuration.

---

# 14. Implementation order — v0.6 additions

Retain v0.5 milestones M0–M18, but split and reorder backend work as follows:

| Milestone | Deliverable | Acceptance condition |
|---|---|---|
| M5.1 | Declarative initial x86-64 target description | Generated register, instruction, ABI, and constraint tables match the reviewed target schema |
| M5.2 | Generic target-resource query layer | No architectural register names or fixed candidate lists occur in generic allocator code |
| M5.3 | Online register allocator | Uses live `SC_Value` descriptors as sole ownership authority; no duplicate ownership table |
| M5.4 | Demand-driven spill/reload | Spills only when constraints require them; slot reuse and value preservation tests pass |
| M5.5 | Online instruction selector | Reduction-time selection emits concrete records without AST/DAG/DP tables |
| M5.6 | Selector correctness bridge | Generated rules, instruction effects, Lean model, and differential tests agree |
| M6.1 | Declaration/function commit boundaries | Completed units can be committed and invalidated independently |
| M6.2 | Persistent declaration and dependency identities | Stable identities survive process restarts and are validated against content/configuration |
| M6.3 | Incremental preprocessor cache | Include and macro-environment dependencies are complete for the supported subset |
| M6.4 | Function compilation cache | Unchanged functions are reused only when all semantic and target dependencies match |
| M10.1 | Stable instruction-spool artifact identity | Spool format and target identity are validated before reuse |
| M11.1 | Incremental peephole | Changed functions rerun the required rules; unchanged validated functions are reused |
| M12.1 | Incremental local DCE | Affected blocks are invalidated soundly; conservative whole-function fallback works |
| M13.1 | Incremental disk-backed CFG summaries | Cached summaries match a clean fixed-point solve |
| M14.1 | Persistent function escape summaries | Changed summaries invalidate dependent callers |
| M15.1 | Incremental interprocedural summary propagation | Recursive and transitive dependencies converge to the same result as a clean solve |
| M17.1 | Persistent build database | Journal, indexes, checksums, and recovery work after interrupted builds |
| M18.1 | `reggolloc` ELF reader and input spool | Validates supported ELF64 ET_REL inputs without whole-file buffering |
| M18.2 | External symbol index and resolution | External sort/merge resolves supported bindings using bounded RAM |
| M18.3 | Section layout and relocation | Supported relocations match reference calculations and overflow checks |
| M18.4 | Static ELF writer | Produces a valid static non-PIE ELF executable for supported inputs |
| M18.5 | Incremental object/link metadata | Unchanged object metadata is reused after complete identity validation |
| M18.6 | Transactional link publication | Failed or interrupted links leave prior executable and prior valid database state intact |

The original v0.5 self-hosting and C23-expansion milestones follow these additions. No milestone is considered complete merely because its CLI option or file exists; its acceptance condition and tests must pass.

---

# 15. Permanent design prohibitions and resource policy — v0.6 replacement additions

Retain all v0.5 prohibitions and add:

```text
Hardcoded register candidate lists in generic allocator  FORBIDDEN
Hardcoded register priority orders in generic allocator  FORBIDDEN
Generic allocator assumptions about register count        FORBIDDEN
Generic allocator assumptions about register aliases      FORBIDDEN
Separate baseline register ownership table                FORBIDDEN
Expression-sized instruction-selection candidate lists   FORBIDDEN
Instruction-selection AST/DAG/DP table                    FORBIDDEN
Whole-project dependency graph in RAM                     FORBIDDEN
Whole-project incremental cache in RAM                    FORBIDDEN
Whole-object input buffering in reggolloc                  FORBIDDEN
Whole-symbol-table RAM image in reggolloc                  FORBIDDEN
Whole-relocation-array RAM image in reggolloc              FORBIDDEN
Reuse of artifacts with unverified dependencies           FORBIDDEN
Partial publication of cache or executable state          FORBIDDEN
```

Add to permitted and encouraged designs:

```text
Declarative target register/resource descriptions
Target-local register-view identifiers
Generic resource conflict checking
Online allocation over authoritative live value descriptors
Demand-driven spill/reload using existing frame-slot ownership
Single-pass reduction-time instruction selection
Generated target rule and effect tables
Persistent stable identities and content/dependency fingerprints
Disk-backed append journal and external indexes
Dependency-based invalidation and conservative rebuild fallback
Function-level compilation cache
Basic-block and function-summary invalidation
Disk-backed object, symbol, and relocation indexes
External merge sorting for linker symbol resolution
Incremental metadata reuse with complete identity validation
Transactional build-database and executable publication
```

The original rule remains: there is no hard-coded compiler-wide, optimizer-wide, allocator-wide, or linker-wide byte budget. Resource limits may be user-configurable operational safeguards, but they MUST NOT truncate semantic state or change correctness. Dynamic state grows according to actual requirements and fails explicitly when the operating system or configured operational policy cannot provide it.

---

# 16. Final design summary — v0.6 replacement

spaceyC v0.6 is a staged C23-subset compiler written in C23. It directly emits concrete target instructions, constructs no AST or architecture-neutral IR, and optimizes one canonical target-instruction spool per function.

Its backend uses a declarative target description. Online instruction selection runs during expression reduction and emits concrete instructions immediately. Generic register allocation scans the live expression-value descriptors, consults target-described resource constraints, and spills only when required. It does not maintain a duplicate ownership table, fixed register pool, or architectural priority list.

The compiler and linker are aggressively incremental:

- Source and preprocessing units have stable content identities and dependency records.
- Declarations and functions have independently committable semantic results.
- Unchanged functions are reused only when source, macro environment, visible declarations, type dependencies, target, ABI, compiler rules, optimization mode, and relevant debug configuration match.
- Changed functions rerun only the affected compilation and optimization work where dependency information permits.
- Cross-block dataflow and escape summaries use disk-backed metadata and invalidate through recorded dependencies.
- Persistent build state is journaled, versioned, verifiable, and transactionally committed.
- `reggolloc` reuses validated object metadata, symbol groups, section information, and relocation dependencies; it may perform a full disk-backed relink whenever safe incremental layout reuse cannot be established.

The memory model remains structural rather than cap-based. Large source, function, symbol, relocation, and dependency collections are streamed or stored on disk. RAM is used for the current operation, active parser/value state, target metadata, and reusable buffers. No optional cache or optimization is allowed to become a correctness dependency.

Correctness boundaries remain explicit:

- Unsupported C23 features, target instructions, ABI classes, object types, and relocation kinds are diagnosed.
- Target descriptions are versioned and generated consistently for C and Lean.
- Instruction effects, register-resource overlap, operand constraints, and ABI rules are separately specified and cross-checked.
- Spills preserve the semantic value and its lifetime.
- Online selection cannot reorder expressions contrary to C sequencing rules.
- Unknown instructions remain conservative optimizer barriers.
- DCE uses exact target machine-state effects.
- Escape analysis remains a proof-producing classification, not automatic permission to move allocations or delete memory operations.
- Incremental artifacts are reused only with complete verified dependency identities.
- Any failed build/link transaction leaves previously published outputs intact.

The objective is not to force every input through an arbitrary KiB limit. It is to retain only information needed by the current operation, persist reusable information in compact disk-backed records, invalidate only what a changed dependency actually affects, and fall back to conservative recomputation whenever validity cannot be established.

## 16.1 Known v0.6 implementation boundaries

The v0.5 implementation boundaries remain in force, with these additions:

- The first target description is x86-64 System V ELF64. Generic allocator code is nevertheless target-described and must not embed x86-64 register assumptions.
- Online instruction selection is initially syntax-directed and reduction-time. It does not promise globally optimal instruction selection.
- The first allocator is online and scan-based. More advanced allocation algorithms are deferred until their memory model, target boundary, and correctness proofs are specified.
- The first incremental database may conservatively rebuild whole translation units or functions whenever dependency granularity is insufficient. It must not claim fine-grained reuse it cannot validate.
- The first incremental linker may reuse object metadata and symbol-resolution results while regenerating the complete executable. Stable in-place executable patching is not required.
- The first `reggolloc` profile supports only the explicitly implemented ELF64 relocatable input and static non-PIE executable output subset. Dynamic linking, shared libraries, TLS relocations, GNU linker scripts, archives, COMDAT, and other advanced ELF features remain staged until specified and tested.
- A full relink is an allowed correctness-preserving fallback.

---

# 17. `reggolloc`: low-memory ELF linking architecture

## 17.1 Purpose and boundary

`reggolloc` is the project's separate linker executable. It shares `scstd` but has its own ELF, symbol, section, relocation, layout, and output modules. It is not embedded in the compiler frontend.

The initial profile is deliberately narrow:

- ELF64 input and output.
- x86-64 System V target.
- `ET_REL` object inputs.
- Static, non-PIE executable output.
- Supported `.text`, `.rodata`, `.data`, and `.bss` contributions.
- Supported local/global symbol handling and explicitly implemented binding rules.
- A documented subset of x86-64 relocations.
- Explicit entry symbol, initially `_start` unless overridden.

The linker MUST reject unsupported ELF types, sections, symbol semantics, relocation kinds, dynamic metadata, or ABI requirements. It MUST NOT silently ignore metadata that affects correctness.

## 17.2 Low-memory architecture

The baseline linker is an external-memory, multi-pass linker. RAM stores the current record and reusable I/O workspace; disk stores input spools, section indexes, symbol records, relocation records, and incremental metadata.

| Structure | Contents | Storage |
|---|---|---|
| Input spool | Staged object-file bytes or references to immutable object files | Disk |
| Section index | Input section identity, size, alignment, output assignment and offsets | Disk-backed records |
| Symbol index | Definitions, references, binding, visibility and resolved value | Disk-backed records |
| Relocation index | Relocation type, target section, offset, symbol identity and addend | Disk-backed records |
| Output image | Final ELF bytes under construction | Temporary output file |

Object files are read with positional or sequential I/O. The linker MUST NOT retain complete input objects or section contents in RAM. Symbol resolution uses external sorting or another measured disk-backed index; the initial low-memory implementation uses external merge sorting to group symbol records by exact symbol identity.

RAM use is independent of the total number of object files, symbols, sections, and relocations, excluding bounded target metadata and the active I/O/sort buffers. Disk usage grows with inputs and metadata. The linker reports process RSS separately from its own scratch and mapped/reserved storage.

## 17.3 Link stages

1. **Ingest and validate:** read one ELF object at a time; validate headers, section headers, string tables, symbol tables, and relocation-section relationships; record stable input identities and metadata.
2. **Section collection:** append compact section records to the disk-backed section index. Preserve section type, flags, alignment, entry size, link/info relationships, and all fields needed by the supported subset.
3. **Symbol extraction and sort:** emit compact symbol records, then externally sort/group them by symbol identity. Do not build a full in-memory symbol table.
4. **Symbol resolution:** apply the explicitly supported binding and visibility rules, diagnose duplicate or unresolved definitions, and write resolved symbol metadata to disk.
5. **Layout:** assign output-section and segment positions using checked arithmetic and alignment. Account for file size versus memory size, including `.bss` semantics.
6. **Content emission:** stream section contents from input spools into the temporary output at their assigned offsets.
7. **Relocation:** process relocation records sequentially. Read the required target bytes and symbol data, compute the relocation, check range/overflow, and write the relocated bytes directly to the temporary output with positional I/O.
8. **ELF finalization:** write ELF header, program headers, section headers where required by the selected output profile, and all required metadata.
9. **Validation and publication:** validate the finished image, close and check all descriptors, then atomically publish the executable. Any failure removes the temporary output and leaves the prior executable untouched.

## 17.4 Initial relocation subset

The first implementation may support a deliberately limited subset, including the following x86-64 relocation formulas when the corresponding object and output semantics are implemented:

| Relocation | Formula |
|---|---|
| `R_X86_64_64` | `S + A` |
| `R_X86_64_PC32` | `S + A - P` |
| `R_X86_64_PLT32` | Direct `S + A - P` only when the resolved symbol is non-preemptible and the selected static-link contract permits it |
| `R_X86_64_32` | `S + A`, with unsigned range validation |
| `R_X86_64_32S` | `S + A`, with signed range validation |

Here `S` is the resolved symbol address, `A` is the addend, and `P` is the relocation field's address. Any PLT-related interpretation beyond the explicitly supported static direct-binding case is unsupported. Every relocation checks field width, signedness, overflow, target section bounds, and symbol resolution. Unknown relocation types are fatal diagnostics.

## 17.5 ELF layout

The initial executable uses `PT_LOAD` segments with permissions and alignment consistent with the supported target ABI and ELF rules. File size and memory size are distinct. In particular, `.bss` contributes to the in-memory image without requiring corresponding zero-filled bytes in the file; segment `p_memsz` may exceed `p_filesz`.

All file offsets, virtual addresses, alignments, sizes, and additions are checked for overflow. The linker MUST NOT infer aggregate ABI behavior or dynamic-loader behavior from the scalar code-generation subset.

## 17.6 Incremental linker database

The persistent linker database records:

- Input object identity and content fingerprint.
- ELF and linker-format versions.
- Input section identities and section-content fingerprints.
- Symbol definitions and references.
- Symbol-resolution groups and their contributing objects.
- Relocation records and their symbol/section dependencies.
- Output section assignments, address assignments, and layout version.
- Link options, entry point, target, ABI, and linker version.
- Previous successful output identity.

For an unchanged object whose exact fingerprint and parser version match, validated section, symbol, and relocation metadata may be reused. A changed object updates its records and invalidates affected symbol-resolution groups, relocation results, and layout records.

If a symbol's selected definition changes, re-resolve its group and invalidate every relocation depending on that symbol. If a section's size, alignment, flags, or membership changes, invalidate layout results that depend on it. The initial implementation may regenerate the complete executable even when most input metadata is reused.

Incremental layout may preserve existing addresses only when reserved space, segment constraints, relocation ranges, and all affected references are proven valid. When growth or changed alignment breaks those assumptions, perform a full disk-backed relink. Correctness takes precedence over preserving addresses.

## 17.7 Symbol resolution

Symbol records are sorted or indexed by exact name and version/namespace identity where applicable. The initial profile must document exactly which ELF binding, visibility, common-symbol, weak-symbol, and duplicate-definition rules it supports. Unsupported semantics are diagnosed.

The first milestone may support local and global strong definitions and unresolved-reference detection, while weak/common/COMDAT behavior remains explicitly unsupported. It must not pretend that this subset implements all ELF symbol resolution.

## 17.8 Failure and transaction behavior

All output is written to a temporary file in the destination directory. The final output is published only after all input validation, symbol resolution, layout, relocation, ELF finalization, and output validation succeed.

Incremental database changes are committed transactionally with a versioned journal. A failed link MUST NOT expose a mixture of old and new metadata as valid. Recovery after a crash must reject incomplete transactions and preserve the previous committed database state. A cache/database failure may cause a full relink; it may not cause optimistic reuse.

## 17.9 Initial CLI

```sh
reggolloc --static --no-pie -o program main.o math.o runtime.o
```

Initial options:

| Option | Meaning |
|---|---|
| `-o FILE` | Output executable |
| `--entry=SYMBOL` | Entry symbol; initially `_start` by default |
| `--static` | Static output profile |
| `--no-pie` | Fixed-address non-PIE output |
| `--build-dir=PATH` | Persistent linker metadata directory |
| `--no-incremental` | Ignore cached linker metadata and rebuild |
| `--stats` | Report linker memory, I/O, disk and resolution statistics |
| `--Map=FILE` | Write link map through bounded/disk-backed output |
| `--version` | Print linker version |

The initial profile does not implicitly locate or link libc, startup objects, compiler runtimes, or system libraries. Those inputs must be supplied explicitly until hosted linking support is separately specified.

## 17.10 Linker statistics

`--stats` reports at least:

```text
reggolloc statistics

input object count:          ...
input bytes:                 ...
section records:             ...
symbol records:              ...
resolved symbols:            ...
unresolved symbols:           ...
relocation records:           ...

linker scratch peak:          ... bytes
active I/O buffer:            ... bytes
external-sort workspace:      ... bytes
section metadata on disk:     ... bytes
symbol metadata on disk:      ... bytes
relocation metadata on disk:  ... bytes

bytes read:                   ...
bytes written:                ...
temporary disk peak:          ... bytes
peak process RSS:             ... bytes
incremental cache hits:       ...
invalidated object records:    ...
relocations recomputed:        ...
full relink fallback:         yes/no
```

---

# 18. Aggressive incrementality — common architecture

## 18.1 Two distinct forms of incrementality

Every subsystem distinguishes:

**Streaming incrementality:** processing new information without requiring all prior information in RAM.

**Change incrementality:** reusing completed work when its inputs and dependencies have not changed.

A streaming lexer that reparses an entire file after every edit is streaming but not change-incremental. Both forms are required where meaningful.

Incrementality does not mean that no unit is ever rebuilt. It means a unit is not rebuilt without a dependency, configuration, validation, or recovery reason. Rebuilding a larger unit is mandatory when finer-grained validity cannot be established.

## 18.2 Incremental processing units

| Subsystem | Smallest initial independently committable unit |
|---|---|
| Source manager | Source file revision or validated source range |
| Lexer | Reusable token batch tied to source revision and lexical configuration |
| Preprocessor | Directive/expansion unit with incoming macro-environment identity |
| Parser | External declaration; function definition where independently valid |
| Type system | Canonical type record and its dependency set |
| Symbol system | Binding/update and owning scope/declaration |
| Instruction selector | Expression reduction within a function rebuild |
| Code generator | Instruction record; committed function artifact at function completion |
| Peephole optimizer | Affected instruction window, committed with function result |
| Local DCE | Basic block |
| Cross-block DCE | Basic-block summary and fixed-point dependency region; whole function is safe fallback |
| Escape analysis | Function summary and its direct-call constraints |
| Assembly/object writer | Function or output section, subject to format constraints |
| Linker input | Object file and its section/symbol/relocation metadata |
| Linker resolution | Symbol-resolution group |
| Linker relocation | Relocation record and its symbol/section dependencies |
| Compiler driver | Translation unit and final link action |

## 18.3 Stable identities

Stable IDs are integer identities, not raw memory addresses. The implementation may use 64-bit IDs for persistent identities:

```c
typedef uint64_t SC_FileId;
typedef uint64_t SC_DeclarationId;
typedef uint64_t SC_FunctionId;
typedef uint64_t SC_SymbolId;
typedef uint64_t SC_TypeId;
typedef uint64_t SC_ArtifactId;
typedef uint64_t SC_TargetId;
typedef uint64_t SC_DependencyId;
```

The exact identity scheme is implementation-defined but must be stable across process restarts for unchanged logical inputs. IDs may be derived from canonical paths, content identities, declaration positions/anchors, symbol identity, or collision-checked hashes. Hashes are indexes, not proof of equality: collisions must be resolved by checking the complete identity data.

Function-local IDs, including escape-node IDs and local labels, must not survive their owning function lifetime unless converted into separately defined persistent summary identities.

## 18.4 Artifact identity

Every reusable artifact records:

- Artifact kind and format version.
- Owning source/object identity.
- Input content fingerprint.
- Relevant dependency fingerprint or dependency-record identity.
- Compiler/tool version.
- Target and ABI identity.
- Language and execution mode.
- Optimization and code-generation configuration where relevant.
- Target-description, instruction-rule, and effect-model versions where relevant.
- Debug configuration where it affects output.
- Result fingerprint.
- Transaction generation and committed/valid state.

An artifact is reusable only when all relevant fields match. A field may be omitted only when the artifact's semantics demonstrably do not depend on it.

## 18.5 Persistent build database

The compiler maintains a disk-backed incremental database. It contains source fingerprints, preprocessing dependencies, declaration and function identities, type/symbol dependencies, function artifact records, optimizer summaries, object-file fingerprints, linker symbol/relocation dependencies, and output-version information.

The database MUST NOT be loaded entirely into RAM. The baseline uses an append-oriented journal plus disk-backed indexes and reusable page/I/O buffers. An in-memory hot cache is optional and bounded by an explicit operational policy; correctness must never depend on its presence.

Compaction uses external processing and does not require two complete database images in RAM. Journal records include checksums or equivalent corruption detection, format versions, transaction IDs, and commit markers. Incomplete records and transactions are ignored during recovery.

The database is a cache and acceleration structure, not the semantic authority. Deleting it must result in a correct clean build.

## 18.6 Dependency recording and invalidation

Each committed unit records every dependency that can affect its result. A source edit invalidates its lexical/preprocessor results and then propagates through recorded dependencies. A public type, declaration, ABI property, macro environment, target rule, or compiler option change invalidates dependent units.

A function-body-only change should not invalidate unrelated function bodies when their visible semantic environment and other dependencies remain identical.

A changed callee escape summary invalidates callers whose summary constraints depend on it. A changed symbol definition invalidates dependent relocations. A changed section layout invalidates affected relocations and output metadata.

Dependency traversal is disk-backed. The implementation need not construct a whole-project in-memory graph. If a reverse dependency index is unavailable or corrupt, scan the relevant dependency records or rebuild the containing translation unit/project conservatively.

## 18.7 Incremental preprocessing

The preprocessor records:

- Files actually included and the exact include-search result selected.
- Negative `__has_include` probes where supported.
- Macro definitions consulted by conditional inclusion or expansion.
- Command-line macro definitions.
- Relevant predefined macro values.
- Include path order and sysroot identity.
- Language/preprocessor mode and feature configuration.

A cached preprocessing unit is reusable only when its incoming macro environment and relevant dependency identities are equivalent. Header content identity alone is insufficient because macro state can change its result.

Operations involving environment-dependent predefined macros such as `__DATE__`, `__TIME__`, and `__COUNTER__` participate in cache identity or make the affected result non-reusable under the current cache policy. If equivalence cannot be established, the cache entry is invalid.

Expanded tokens remain streaming. Token batches may be stored on disk as cache artifacts, but a complete expanded translation unit is not required in RAM.

## 18.8 Incremental parsing and semantic analysis

The parser processes one external declaration or function definition at a time. At a unit boundary it validates the unit, commits persistent semantic metadata and dependencies, and rewinds operation-local scratch state.

File-scope information required by later declarations remains in compact persistent records. Later declarations may affect linkage conflicts, tentative definitions, type compatibility, inline rules, and translation-unit diagnostics. Such constraints are represented as deferred semantic records rather than requiring retained syntax.

A cached function is reusable only if its preprocessed body and all visible semantic dependencies match, including relevant declarations, types, calling convention, target, ABI, language mode, builtins/interposition settings, instruction selector version, and optimization configuration.

Reusing a function artifact does not bypass translation-unit-level validation. The compiler must still update and validate global symbol/linkage records and any summary constraints affected by changed declarations.

## 18.9 Incremental code generation and optimization

A changed function rebuilds its canonical spool and reruns the required passes. An unchanged function may reuse a finalized target artifact only when its complete artifact identity matches.

Peephole, local DCE, cross-block DCE, and escape analysis record the input fingerprint and pass/model versions. Cached analysis summaries are discarded or recomputed when their assumptions change. When fine-grained optimizer invalidation is difficult to prove, the whole function is reoptimized.

## 18.10 Incremental diagnostics

Diagnostics belong to processing units. When a unit is invalidated, its previous diagnostics are marked stale. New diagnostics replace them only when the unit's new result commits. A failed rebuild must not present stale diagnostics as current.

Diagnostics remain streamed to the user and are not accumulated into an unbounded in-memory list.

## 18.11 Transaction protocol

A build transaction stages changed artifacts and dependency records under a new transaction generation. It validates all staged outputs, then commits metadata and publishes final artifacts in a defined order that preserves the previous valid generation until the new generation is complete.

The implementation must define crash-recovery behavior for every point between staging and publication. A failed build may leave temporary files or uncommitted journal records, but recovery must not treat them as valid artifacts. Output publication uses same-filesystem temporary files and atomic rename where applicable.

A cache miss, cache corruption, or unavailable optional index triggers recomputation. It never authorizes speculative reuse.

---

# 19. v0.6 conformance checklist

A v0.6 implementation is conforming to these architectural additions only when all of the following are true:

1. Generic register allocation contains no architectural register-name or fixed-candidate logic.
2. The active `SC_Value` descriptors are the sole baseline authority for temporary register/value locations.
3. Register resource aliases, classes, ABI reservations, spill rules, and costs come from the target description.
4. Online instruction selection emits concrete target instructions during expression reduction without retaining expression trees or candidate sequences.
5. Selection and allocation rule identities are included in cache keys.
6. A clean build and a valid incremental build produce semantically equivalent artifacts.
7. Cache invalidation follows recorded dependencies and falls back conservatively when dependencies are incomplete.
8. Build and linker databases are disk-backed and recover from interrupted transactions without accepting partial state.
9. `reggolloc` processes object, symbol, section, and relocation collections without whole-input RAM arrays.
10. Incremental link results are equivalent to clean full-link results for the supported linker profile.
11. Unsupported language, target, object, relocation, and ABI features are diagnosed rather than silently ignored.
12. All outputs remain transactional: a failed operation does not replace the last valid published artifact.

---

**Version:** 0.6  
**Revision focus:** target-described online allocation, reduction-time instruction selection, aggressive incremental compilation and linking, and the low-memory `reggolloc` ELF linker.
