# Compositional Verification for a C23-to-Assembly Translation Validator

**Document type:** Technical design specification  
**Project:** Standalone C23 program verifier  
**Primary verification method:** SAT-based bit-vector reasoning  
**Initial target:** x86-64 System V ABI  
**Implementation language:** C23  
**External dependencies:** None  
**Status:** Proposed architecture; not an implemented or mechanically verified system

---

## 1. Executive Summary

The verifier accepts a C23 program and the assembly produced for that program by an untrusted compiler. It checks whether the assembly preserves the observable behavior permitted by the source program.

The compiler is treated as a black box. The verifier does not need to understand the compiler's optimizer, register allocator, intermediate representation, instruction selector, or internal architecture. It parses the source language and target assembly, constructs semantic models for both, and proves that their behaviors correspond.

The central strategy is **compositional verification**. Instead of placing an entire program into one enormous SAT query, the verifier divides the source and target programs into components. It proves local relationships between those components, records the assumptions and guarantees of each proof, and composes the local results into a whole-program result.

The main verification units are:

1. Primitive semantic operations.
2. Basic blocks and larger control-flow regions.
3. Functions.
4. Translation units or modules.
5. The linked program.

Each component is described by a contract. A contract records its preconditions, postconditions, memory effects, frame conditions, definedness requirements, termination requirements, and ABI obligations. A relational contract additionally records how source-language state corresponds to target-machine state.

Calls can then be verified using already-proved summaries rather than repeatedly expanding every callee. Control-flow regions can be verified using relational cutpoints. Loops can be handled with inductive invariants. Recursive functions can be grouped into strongly connected components and verified using an explicit induction or fixed-point rule.

The discovery engine may heuristically propose contracts, state mappings, cutpoints, and loop invariants. It is not trusted. Every proposed fact must be discharged by the proof engine and checked through the trusted proof path.

The SAT solver is also not trusted to establish correctness by itself. It returns a satisfying assignment for a counterexample or an UNSAT proof certificate. An independent checker validates UNSAT certificates. The semantic encoders and the connection between source semantics, target semantics, and generated Boolean formulas remain part of the trusted foundation unless separately verified.

The intended soundness statement is:

> If the verifier accepts a source program, target assembly, environment manifest, and proof bundle, then the target program refines the source program under the explicitly modeled C23 semantics, target ISA semantics, ABI, and execution environment.

The verifier must return `UNKNOWN` or `UNSUPPORTED` whenever it cannot justify a result. It must never convert a missing semantic model, an exhausted loop bound, a solver timeout, or a failed proof attempt into `VERIFIED`.

---

## 2. Goals and Non-Goals

### 2.1 Goals

The system should:

- Verify C23 source against generated assembly without trusting the compiler.
- Use SAT as the fundamental decision procedure for the initial supported language subset.
- Implement all parsing, semantic modeling, symbolic execution, circuit generation, SAT solving, and proof checking internally.
- Avoid third-party libraries and frameworks.
- Support independent verification of functions and control-flow regions.
- Reuse verified function contracts at call sites.
- Support relational state mappings that do not require source variables to remain in particular registers or stack slots.
- Check memory effects and preservation of unrelated memory.
- Support bounded loop verification initially and invariant-based loop verification later.
- Support separate compilation and module-level composition.
- Produce counterexamples for failed obligations.
- Produce independently checkable UNSAT certificates.
- Cache proof artifacts safely and invalidate dependent proofs when assumptions change.
- Eventually validate a self-hosting compiler executable compiled by an untrusted compiler.

### 2.2 Non-Goals for the First Implementation

The first implementation will not attempt full C23 coverage. It will explicitly reject or mark unsupported constructs that have not received a sound semantics.

Initial exclusions should include:

- Floating-point arithmetic.
- C atomics and concurrent execution.
- Signal handling.
- `setjmp` and `longjmp`.
- Inline assembly.
- Complex ABI cases involving aggregates, variadic functions, vector types, and floating-point arguments.
- Unbounded heap reasoning.
- Arbitrary pointer-to-integer conversions when address identity or provenance cannot be modeled.
- Unmodeled system calls and external libraries.
- Full proofs of arbitrary program termination.
- General equivalence of arbitrary C programs, which is undecidable.

Unsupported behavior is not silently approximated. The verifier must explain which construct or semantic obligation it cannot handle.

### 2.3 Translation Validation, Not Compiler Verification

The primary task is **translation validation**: validate one particular translation from one particular source program to one particular target program.

This differs from proving a compiler correct for every possible input program.

For a source program `P` and assembly program `A`, translation validation attempts to establish:

\[
A \sqsubseteq P
\]

under a fixed target, ABI, C implementation configuration, and execution environment.

A separate compiler-correctness theorem would have the form:

\[
\forall P,\quad \operatorname{Compile}(P) \sqsubseteq P
\]

The second theorem is much stronger. Validating a particular self-hosted compiler executable does not, by itself, prove that the compiler correctly compiles every possible C program.

---

## 3. Semantic Foundation

Compositional reasoning is only sound when the behavior being composed is precisely defined. This section specifies the semantic objects used throughout the design.

### 3.1 Source and Target Configurations

A source configuration represents the C abstract-machine state needed by the supported C23 subset.

A simplified source configuration is:

\[
S_C = (pc_C, Env_C, Mem_C, Obj_C, Ext_C)
\]

where:

- `pc_C` identifies the current source control-flow location.
- `Env_C` maps source variables and temporaries to abstract values.
- `Mem_C` represents source-visible object storage.
- `Obj_C` records object identity, size, alignment, lifetime, and other metadata.
- `Ext_C` represents relevant external-environment state.

A target configuration represents the target ISA state:

\[
S_A = (pc_A, Reg_A, Flag_A, Mem_A, Ext_A)
\]

where:

- `pc_A` is the instruction address or symbolic instruction location.
- `Reg_A` maps architectural registers to bitvectors.
- `Flag_A` represents architectural flags.
- `Mem_A` is the target address-space memory model.
- `Ext_A` represents relevant external-environment state.

The source and target configurations are not expected to have identical structure. A source variable may be stored in a target register, spilled to memory, recomputed, merged with another value, or eliminated entirely.

### 3.2 Transitions

The source semantics define a transition relation:

\[
S_C \xrightarrow{\ell_C} S'_C
\]

The target semantics define a transition relation:

\[
S_A \xrightarrow{\ell_A} S'_A
\]

The labels `\ell_C` and `\ell_A` describe observable events, internal steps, or termination events. Internal steps are not necessarily observable. Observable events may include:

- Function return values at a specified boundary.
- Writes to externally observable objects.
- Volatile accesses.
- I/O operations.
- System calls represented by environment contracts.
- Program termination or abnormal termination, according to the configured observation model.
- Other events explicitly declared observable by the model.

The exact set of observations must be fixed by the environment manifest. The verifier must not silently ignore an effect merely because it is inconvenient to compare.

### 3.3 Traces and Behaviors

A program execution produces a trace of observable events. Let:

\[
\operatorname{Beh}_C(P, s, E)
\]

be the set of source behaviors from source state `s` under environment `E`, and:

\[
\operatorname{Beh}_A(A, t, E)
\]

be the corresponding set of target behaviors.

The set-valued formulation matters because C can permit multiple behaviors through unspecified choices or environment nondeterminism. A compiler may choose one permitted behavior. It must not introduce a behavior forbidden by the source.

The default acceptance policy should be **termination-sensitive trace refinement**:

\[
\operatorname{Beh}_A(A,t,E)
\subseteq
\operatorname{Beh}_C(P,s,E)
\]

for related initial states and source executions whose behavior is defined.

Termination is part of the behavior model. Under this policy, a target that diverges where the source has only a terminating behavior is not accepted. If a project later wants a weaker policy, such as safety-only refinement that abstracts divergence, it must be an explicit separate mode and must be labeled accordingly.

For deterministic programs with a single permitted defined behavior, refinement generally reduces to equality of observable traces and termination outcomes.

### 3.4 Undefined Behavior and Definedness

C source semantics must distinguish defined execution from undefined behavior.

Let:

\[
D_P(s,E)
\]

mean that the source execution from state `s` under environment `E` is defined for the modeled execution.

Verification obligations apply to defined source behaviors. An input or path that causes source undefined behavior does not create an obligation to preserve that undefined behavior.

However:

- Undefined behavior on one path does not excuse an incorrect translation on a different defined path.
- The verifier must derive definedness from the C23 rules and the configured implementation, not from assumptions chosen to make a proof succeed.
- An unsupported construct that might be undefined, implementation-defined, or unspecified must not be silently classified as harmless.
- The target must not produce an additional observable behavior on a source-defined execution.

Examples of relevant source definedness conditions include signed overflow restrictions, division by zero, invalid shift counts, invalid pointer operations, out-of-bounds accesses, invalid object lifetime use, and alignment requirements.

### 3.5 Refinement Direction

The intended correctness direction is target-to-source behavioral refinement:

\[
\boxed{\operatorname{Beh}_A \subseteq \operatorname{Beh}_C}
\]

The target is allowed to resolve source nondeterminism by choosing one permitted outcome. It is not allowed to add an outcome the source does not permit.

This direction must be preserved by every local proof rule and every composition rule.

### 3.6 Initial-State Relation

At function entry or program entry, source and target states are related by an initial relation:

\[
R_0(S_C,S_A)
\]

This relation includes:

- Argument-value correspondence.
- Global-variable correspondence.
- Relevant initial memory correspondence.
- Target ABI state requirements.
- Environment-state correspondence.
- Any permitted freedom in unspecified register or padding bits.

The verifier must not assume arbitrary target registers are zero merely because that makes a proof easier. Registers not defined by the ABI or by the entry contract remain unconstrained unless their value is proven irrelevant.

---

## 4. Compositional Verification Model

### 4.1 Basic Idea

A large program is partitioned into components. Each component receives a local proof obligation and a contract describing the conditions under which that proof is valid.

The principal levels are:

| Level | Verification unit | Main mechanism |
|---|---|---|
| 0 | Primitive operation | Bitvector and instruction semantics |
| 1 | Basic block or region | Relational symbolic execution |
| 2 | Function | Function contracts and loop invariants |
| 3 | Module / translation unit | Contract linking |
| 4 | Whole program | Global composition and entry-point reasoning |

The levels are logical organization, not mandatory compiler IR layers. The verifier does not need to construct or trust an intermediate representation from the compiler. It may use internal control-flow and symbolic-state structures solely to reason about the source and target semantics.

### 4.2 Relational Judgment

For source component `C_i` and target component `A_i`, define a relational judgment:

\[
\boxed{
\Gamma \vdash
\{P_i \land R_i\}
\ C_i \sqsubseteq A_i\
\{Q_i \land R'_i\}
}
\]

where:

- `\Gamma` is the environment of verified contracts and explicit external assumptions.
- `P_i` is the component precondition.
- `R_i` relates source and target entry states.
- `Q_i` is the component postcondition.
- `R'_i` relates source and target exit states.

The judgment means that all behaviors of the target component, under the stated assumptions, are permitted by the source component, and that the exit states satisfy the required relation.

The actual implementation may represent `P`, `Q`, and `R` as symbolic Boolean formulas over bitvectors, object identities, memory expressions, and finite control-state values.

### 4.3 Sequential Composition

A simplified sequential composition rule is:

\[
\frac{
\Gamma \vdash \{P\}\ C_1 \sqsubseteq A_1\ \{Q\}
\qquad
\Gamma \vdash \{Q\}\ C_2 \sqsubseteq A_2\ \{R\}
}
{
\Gamma \vdash \{P\}\ C_1;C_2 \sqsubseteq A_1;A_2\ \{R\}}
\]

This rule is schematic. The real rule must carry source-target state relations, effect summaries, exceptional exits, definedness, and progress or termination obligations.

The intermediate condition `Q` is the bridge between the local proofs. The second proof may rely on `Q` only because the first proof establishes it.

### 4.4 Compositionality Requirements

Every composition operation must establish:

1. **Assumption validity:** The caller or predecessor proves the callee or successor precondition.
2. **Guarantee validity:** The local component proof establishes its postcondition.
3. **State compatibility:** The predecessor's post-state relation matches the successor's pre-state relation.
4. **Effect compatibility:** Memory and external effects are represented consistently.
5. **Control-flow coverage:** All feasible exits and transitions are accounted for.
6. **Progress or termination compatibility:** Composition cannot hide forbidden divergence.
7. **Observation compatibility:** Observable events preserve the selected refinement relation.

A component contract is not a license to assume facts. It is a theorem that can be used only after its proof has been checked and its precondition discharged.

---

## 5. Function Contracts

### 5.1 Contract Contents

Every function receives a contract. A function contract must describe more than its return value.

A proposed internal representation is:

```c
typedef struct {
    Predicate precondition;
    Predicate postcondition;

    MemorySet reads;
    MemorySet writes;
    Predicate frame_condition;

    Predicate definedness;
    TerminationSpec termination;

    ABIContract abi;
    EffectSummary observable_effects;

    StateRelation entry_relation;
    StateRelation exit_relation;

    ProofID certificate;
    ContractID contract_id;
} FunctionContract;
```

These are conceptual C23 structures. The implementation will need concrete representations for formulas, symbolic expressions, memory sets, and proof identifiers.

The fields mean:

- **Precondition:** The conditions under which the function's summary is valid.
- **Postcondition:** The guarantee about return values and final source-visible state.
- **Reads:** The memory locations the function may inspect.
- **Writes:** The memory locations the function may modify.
- **Frame condition:** The guarantee that memory outside the permitted write footprint is preserved.
- **Definedness:** The conditions needed to avoid undefined source behavior.
- **Termination:** Whether the function terminates under the precondition, and under what measure or proof.
- **ABI contract:** Argument, return, stack, register, and calling-convention obligations.
- **Observable effects:** I/O, volatile effects, external calls, and other visible events.
- **Entry relation:** The mapping from source entry state to target entry state.
- **Exit relation:** The mapping from source final state to target final state.
- **Certificate:** The proof artifact establishing the contract.

### 5.2 Simple Arithmetic Example

Source:

```c
unsigned add(unsigned a, unsigned b)
{
    return a + b;
}
```

For a target where `unsigned` is 32 bits, a contract can be written:

\[
P_{add}=\top
\]

\[
Q_{add}: r=(a+b)\bmod 2^{32}
\]

If the function has no memory effects:

\[
F_{add}: M'=M
\]

The source arithmetic is unsigned and therefore uses modulo arithmetic at the specified width. The target instruction sequence must return the same 32-bit value and preserve all ABI-required state.

### 5.3 Memory-Mutation Example

Source:

```c
void increment(unsigned *p)
{
    *p += 1;
}
```

A simplified contract is:

\[
P: \operatorname{ValidWritable}(p,4)
\]

\[
Q: \operatorname{Load32}(M',p)
 = \operatorname{Load32}(M,p)+_{32}1
\]

A frame condition states that all memory outside the permitted four-byte object footprint is preserved:

\[
F:\ \forall a\notin\operatorname{Footprint}(p,4),\quad M'[a]=M[a]
\]

The implementation must define the footprint in terms of the source object model and the target address mapping. It must not assume that a source pointer is valid without proving the precondition at every call site.

### 5.4 Read and Write Sets

Read and write sets may be:

- Statically known finite sets.
- Sets of source objects.
- Symbolic object-and-offset ranges.
- Symbolic target address ranges.
- Conservative over-approximations.

Over-approximating effects is safe but may reduce optimization and proof reuse. Under-approximating effects is unsound.

If the verifier cannot determine a sufficiently sound footprint, it must use a conservative footprint or return `UNKNOWN` / `UNSUPPORTED`.

### 5.5 Frame Conditions

Frame conditions allow callers to reason about state that a callee does not modify.

For example, if `G` writes only object `x`, a caller may retain facts about disjoint object `y` across the call, provided disjointness is proved.

The verifier must handle aliasing explicitly. It cannot infer disjointness merely because two source expressions have different names.

### 5.6 Function Contract Soundness

A contract is usable only when:

1. Its function body has been verified against the contract, or the contract is an explicit trusted external assumption.
2. The contract's source and target identities match the current program artifacts.
3. Its target, ABI, language configuration, and semantic model match the current verification run.
4. Every precondition is established at the call site.
5. Its memory and observable-effect assumptions are compatible with the caller's state relation.

### 5.7 External Function Contracts

Calls to functions whose bodies are not available require explicit external contracts.

Examples include:

- Operating-system APIs.
- Runtime support functions.
- Standard-library functions.
- Functions supplied by another binary module.

An external contract is a trust boundary. It must be identified in the final report as an assumption unless the implementation or binary is independently verified.

The verifier must not silently treat `malloc`, `memcpy`, file I/O, system calls, or other external operations as pure or harmless.

---

## 6. Relational State Correspondence

### 6.1 Why State Equality Is Insufficient

The source and target states have different shapes. A source variable named `sum` may be held in `EAX`, spilled to `[RBP-4]`, recomputed from other values, or removed entirely.

Therefore, the verifier needs a relation between states rather than a requirement that each source variable correspond to one fixed target register.

Define:

\[
R(S_C,S_A)
\]

as a predicate relating the source and target states.

A simple relation might be:

\[
R:
\begin{cases}
 x_C = \operatorname{EDI} \\
 y_C = \operatorname{ESI} \\
 M_C \sim M_A \\
 \operatorname{StackValid}(S_A)
\end{cases}
\]

A more advanced relation may express:

- A source value equals an expression over several target registers.
- A source variable is represented by a stack slot.
- Two source values share a register because their live ranges do not overlap.
- A source variable has been eliminated and can be reconstructed from other values.
- A source aggregate corresponds to a target byte range with padding.
- A source pointer corresponds to a target address plus provenance metadata.

### 6.2 Entry and Exit Relations

Each function proof has:

\[
R_{entry}(S_C,S_A)
\]

and:

\[
R_{exit}(S'_C,S'_A)
\]

The entry relation is usually derived from the C function type, calling convention, global state, and initial memory assumptions.

The exit relation checks return values, memory effects, observable events, and required machine-state preservation.

### 6.3 Relation Discovery Is Untrusted

A correspondence engine may propose a relation based on:

- Debug information, if available and explicitly treated as a hint.
- Source variable names.
- Register use and definitions.
- Stack-slot patterns.
- Dataflow analysis.
- Constants and expression matching.
- Control-flow structure.
- Calling-convention rules.
- Memory access patterns.

None of these hints is proof. The proof engine must verify the proposed relation.

Failure to find a relation is not proof of incorrect compilation. It may simply mean that the discovery engine is insufficient. In that case, the result is `UNKNOWN` unless a counterexample is established.

---

## 7. ABI and Function-Boundary Semantics

### 7.1 Initial Target

The initial target is x86-64 using the System V AMD64 ABI on a specified operating-system environment.

The ABI is part of the verification configuration. It is not inferred solely from the assembly text.

### 7.2 Integer Argument Registers

For ordinary integer and pointer arguments in the common scalar case, the first six argument-register positions are:

| Position | 64-bit register | 32-bit subregister |
|---|---|---|
| 1 | RDI | EDI |
| 2 | RSI | ESI |
| 3 | RDX | EDX |
| 4 | RCX | ECX |
| 5 | R8 | R8D |
| 6 | R9 | R9D |

The exact classification rules are more involved for aggregates, vectors, floating-point values, variadic arguments, and mixed classes. Those cases are outside the initial scalar-only ABI subset.

### 7.3 Return Values

Ordinary scalar integer return values are placed in the ABI-prescribed return register, commonly `RAX` or its appropriate subregister. Aggregate and floating-point returns require additional ABI rules.

### 7.4 Callee-Saved Registers

The verifier must check preservation of callee-saved registers required by the ABI, including:

- `RBX`
- `RBP`
- `R12`
- `R13`
- `R14`
- `R15`

The stack pointer must be restored to the required state at function return. Stack alignment obligations must be checked at call boundaries.

### 7.5 Caller-Saved Registers

Caller-saved registers may be modified by a callee. Their values cannot be assumed to survive a call unless the caller saves them or a stronger contract guarantees preservation.

### 7.6 Register Width Semantics

The target semantics must model subregister behavior exactly. In x86-64, writing a 32-bit general-purpose register zero-extends the result into its corresponding 64-bit register. Writes to 8-bit and 16-bit subregisters have different preservation behavior.

This distinction is important for proving integer-width conversions and ABI behavior.

### 7.7 ABI Contract Contents

A function ABI contract should specify:

- Argument classification and locations.
- Argument widths and extension rules.
- Return-value classification and location.
- Stack layout and alignment.
- Callee-saved register preservation.
- Caller-saved register assumptions.
- Red-zone policy, if applicable.
- Variadic-call behavior, if supported.
- Aggregate layout, if supported.
- Exception or unwinding conventions, if supported.

Unsupported ABI cases must be rejected rather than approximated silently.

---

## 8. C23 Frontend and Source Semantics

### 8.1 Frontend Responsibilities

The C23 frontend is responsible for understanding the supported source program according to the selected C implementation configuration.

It must implement:

1. Lexical analysis.
2. Parsing.
3. Declaration and scope processing.
4. Type checking.
5. Integer promotions and usual arithmetic conversions.
6. Lvalue and value conversions.
7. Object layout rules.
8. Expression evaluation semantics.
9. Control-flow semantics.
10. Definedness conditions.
11. Source memory and pointer semantics.
12. Function and translation-unit structure.

The frontend is not required to construct a compiler IR. It may build an AST, typed syntax graph, and control-flow representation for verification.

### 8.2 Translation Phases and Preprocessing

A source-level verifier must account for preprocessing and translation configuration.

There are two possible initial operating modes:

**Mode A: Preprocessed input.** The verifier accepts compiler-preprocessed C and a manifest describing the preprocessing command, macro definitions, include resolution, and relevant options. This is easier to implement, but it means the trusted scope begins after preprocessing.

**Mode B: Raw source input.** The verifier implements the relevant preprocessing and translation phases itself, including macro expansion, conditional inclusion, token handling, and relevant pragmas. This is more complete but significantly larger.

The project must clearly state which mode is in use. A claim about raw C23 source cannot ignore preprocessing, headers, macro definitions, or compiler-specific pragmas that affect semantics.

### 8.3 Implementation-Defined Choices

C23 leaves some choices to the implementation. The verifier must record the relevant choices in a target manifest, including as applicable:

- Sizes and representations of integer types.
- Signedness of plain `char`.
- Integer rank and width configuration.
- Endianness.
- Alignment rules.
- Object and pointer representation assumptions.
- Bit-field layout.
- Floating-point formats, when supported.
- Relevant implementation-defined behavior.

The manifest must match the compiler configuration that produced the assembly.

### 8.4 Integer Semantics

The initial language subset should focus on integer semantics.

Unsigned arithmetic is modeled modulo the width of the resulting unsigned type:

\[
a +_w b = (a+b)\bmod 2^w
\]

Signed arithmetic must model the C-definedness requirements. A signed overflow condition is not simply treated as modular arithmetic.

The frontend must account for:

- Integer promotions.
- Usual arithmetic conversions.
- Signed and unsigned conversions.
- Integer constant types.
- Narrowing conversions.
- Comparison conversions.
- Shift operand rules.
- Division and remainder rules.
- Width-dependent behavior.

The source formula must reflect the type after C's conversion rules, not the apparent width of the literal or variable name.

### 8.5 Initial Supported C Subset

A practical first subset is:

- Function definitions with scalar integer arguments and return values.
- Local scalar integer variables.
- Integer constants.
- Arithmetic and bitwise expressions.
- Comparisons.
- Assignments.
- `if` / `else`.
- `while` and simple `for` loops, initially with bounded unrolling.
- Direct function calls.
- Straightforward returns.

Later extensions can add:

- Arrays.
- Pointers.
- Structs and unions.
- Global variables.
- Dynamic allocation.
- Function pointers.
- Variadic functions.
- Floating point.
- Atomics and concurrency.

Every extension requires explicit semantics and tests.

### 8.6 Unsupported C Constructs

Unsupported constructs must be identified at the correct source location. The verifier must not parse a construct approximately and then claim full verification.

Examples include inline assembly, unsupported attributes, unmodeled pragmas, concurrency, setjmp/longjmp, signal interactions, and implementation-specific extensions not covered by the selected implementation profile.

---

## 9. Target ISA Semantics

### 9.1 Initial Instruction Set

The initial target model is a deliberately restricted subset of x86-64.

A first implementation should support the instructions emitted for simple integer functions, such as:

- `mov` and supported variants.
- `lea`.
- `add`.
- `sub`.
- `imul` for supported widths and forms.
- `and`, `or`, `xor`, `not`.
- `shl`, `shr`, `sar`.
- `cmp` and `test`.
- Conditional branches.
- Unconditional branches.
- `push` and `pop`, if used by supported prologues and epilogues.
- `call` and `ret`.

The list must be tied to exact instruction forms and target features. An instruction mnemonic alone is not a sufficient semantic specification.

### 9.2 Machine State

A simplified machine state is:

\[
S_A=(R,F,M,PC)
\]

where:

- `R` is the register file.
- `F` is the flags state.
- `M` is target memory.
- `PC` is the instruction pointer.

The implementation may include segment state, control state, vector registers, floating-point state, and other architectural state when the supported instruction subset requires it.

### 9.3 Instruction Semantics

Each supported instruction form receives an exact transition function.

For example, a symbolic 32-bit addition conceptually performs:

```c
void exec_add32(State *s, Reg dst, Operand src)
{
    BV a = read_reg32(s, dst);
    BV b = read_operand32(s, src);

    BV result = bv_add(a, b);

    write_reg32(s, dst, result);
    update_add_flags32(s, a, b, result);
}
```

The actual instruction semantics must also encode the exact effects on the carry, overflow, zero, sign, auxiliary, and parity flags as relevant. If a flag is not modeled but can influence later control flow or observable behavior, the proof is incomplete.

### 9.4 Instruction Decoding and Assembly Input

The verifier may initially parse assembly text. However, verifying assembly text does not automatically prove that an assembler produced the intended machine code.

There are two assurance levels:

1. **Assembly-level validation:** Verify the semantics of the parsed assembly under the specified assembler conventions. This assumes the assembler correctly translates that assembly.
2. **Binary-level validation:** Decode the actual object or executable bytes, account for relocations and linking, and verify the resulting machine instructions.

A claim about the final executable requires binary-level validation or an explicit trusted-assembler/linker assumption.

### 9.5 ABI and Linkage

The target frontend must model function entries, calls, returns, relocations, symbol resolution, and the ABI details needed for the selected program subset.

Indirect calls require either a proven target set or a conservative external-call contract. An unresolved indirect call cannot be replaced with an arbitrary known function summary.

---

## 10. Symbolic Execution and Boolean Circuit Construction

### 10.1 Symbolic Values

Symbolic execution represents values as expressions rather than concrete numbers.

The core scalar representation is a fixed-width bitvector:

\[
BV_w=(b_{w-1},\ldots,b_1,b_0)
\]

where each bit is a Boolean variable or Boolean expression.

The circuit engine should support:

- Boolean variables and constants.
- AND, OR, XOR, NOT.
- Multiplexers / if-then-else.
- Equality and unsigned comparisons.
- Signed comparisons.
- Addition and subtraction.
- Multiplication for supported widths.
- Shifts and rotates where required.
- Concatenation and extraction.
- Zero extension and sign extension.
- Conditional selection.

### 10.2 Why SAT Is Sufficient for the Initial Core

The supported machine-state components are finite-width bitvectors and Boolean values. Their semantics can be expanded into Boolean circuits and then converted into CNF.

A general SMT solver is not required for the initial integer-and-machine-state core.

This does not make every possible C23 property easy or automatically finite. Arbitrary unbounded data structures, unbounded allocation, full concurrency, and richer mathematical reasoning require additional abstractions or proof techniques.

### 10.3 Circuit DAG

The Boolean circuit should be represented as a hash-consed DAG where structurally identical expressions can be shared.

Useful optimizations include:

- Structural hashing.
- Constant folding.
- Local Boolean simplification.
- Common-subexpression elimination.
- Gate canonicalization.
- Dead-gate elimination.
- Width-aware simplification.

These optimizations affect performance, not semantics. Their implementation must be tested and, where they alter the formula, included in the trusted encoding path.

### 10.4 Tseitin CNF Encoding

Convert the circuit DAG to CNF using auxiliary variables and a Tseitin-style encoding.

For each gate, create clauses that force its auxiliary variable to equal the gate's Boolean function. Assert the final bad-state or mismatch output as true.

The result is a CNF formula whose satisfiability corresponds to the existence of a counterexample to the obligation.

### 10.5 SAT Query Convention

For a proof obligation `G`, ask whether its negation can occur:

\[
\operatorname{Bad}=\neg G
\]

Then:

- `SAT` means a counterexample to the obligation exists.
- `UNSAT` means the encoded obligation holds, subject to the soundness of the semantic and formula encodings.
- `UNKNOWN` means no conclusion was reached.

The user-facing status must distinguish a genuine program counterexample from a failed invariant, unsupported formula, solver timeout, or malformed proof.

---

## 11. SAT Solver and Proof Certificates

### 11.1 Native SAT Solver

The project includes its own CDCL SAT solver.

Initial features:

- CNF storage.
- Variable and literal representation.
- Two-watched-literal propagation.
- Decision making.
- Conflict analysis.
- First-UIP learning.
- Nonchronological backtracking.
- Variable activity heuristic such as VSIDS.
- Restarts.
- Learned-clause deletion.
- Assumption literals.
- Model extraction.
- Proof logging for UNSAT.

Correctness comes before performance. A small solver with a verifiable result path is preferable to an aggressively optimized solver whose internal invariants are not understood.

### 11.2 SAT Models

For `SAT`, the solver returns a satisfying assignment.

The verifier should:

1. Decode the assignment into source inputs and machine-state values.
2. Reconstruct relevant memory and control-state information.
3. Replay the candidate on independent concrete source and target interpreters where possible.
4. Check that the replay satisfies the relevant path and mismatch conditions.
5. Report the smallest useful counterexample.

A solver model is a candidate counterexample. It should be validated before being presented as a confirmed source/assembly mismatch.

### 11.3 UNSAT Certificates

For `UNSAT`, the solver should produce a proof certificate such as DRAT or LRAT, or a project-specific format with a clearly specified soundness argument.

The project must implement its own independent certificate checker.

The checker validates that the certificate proves the exact generated CNF formula unsatisfiable. It must reject:

- A malformed certificate.
- A certificate for a different formula.
- A certificate with missing proof steps.
- A certificate whose referenced clauses do not exist.
- A certificate that fails the selected proof calculus.

### 11.4 Critical Trust Boundary

An UNSAT certificate proves only that a particular CNF formula is unsatisfiable.

It does **not**, by itself, prove that the CNF correctly represents C23 semantics, x86-64 semantics, the source-to-target relation, or the composition rules.

Therefore, the trusted computing base also includes the semantic encoders and the code that constructs the verification condition, unless those parts are themselves checked by a smaller proof kernel.

The architecture should keep these components small, deterministic, testable, and independently auditable.

### 11.5 Proof Bundle

Each proof bundle should include:

- Formula identity / hash.
- Source identity / hash.
- Target assembly or binary identity / hash.
- Environment-manifest identity.
- Semantic-model version.
- ABI version.
- Component identity.
- Contract identity.
- Dependency proof identities.
- Certificate bytes.
- Variable-to-semantic-value map needed for diagnostics.
- Proof result and resource metadata.

The proof bundle must bind the certificate to the exact inputs and assumptions that generated it.

---

## 12. Relational Cutpoints and Region Composition

### 12.1 Purpose

Function-level summaries are valuable, but some functions are too large to verify as one region. The verifier therefore divides a function into smaller source and target regions.

A **cutpoint** is a pair of source and target control-flow locations where a state relation is established.

The source and target need not have identical block counts or instruction counts.

### 12.2 Example Structure

A source function may have:

```text
Source:
  Entry
    |
  Region C1
    |
  Cutpoint C
    |
  Region C2
    |
  Exit
```

The target may have:

```text
Target:
  Entry
    |
  Region A1
    |
  Cutpoint A
    |
  Region A2
    |
  Exit
```

A verified relation `R1` connects source cutpoint `C` to target cutpoint `A`.

The proof chain is:

\[
R_0\xrightarrow{C_1,A_1}R_1
\xrightarrow{C_2,A_2}R_2
\]

where each arrow is a proved relational transition obligation.

### 12.3 Cutpoint Relations

A cutpoint relation may include:

\[
R_1:
\begin{cases}
 x_C=\operatorname{EAX}\\
 i_C=\operatorname{ECX}\\
 M_C\sim M_A\\
 \operatorname{StackRelation}(S_C,S_A)
\end{cases}
\]

The relation may be more complex than direct register equality. It may relate source values to expressions over target registers, stack slots, or memory.

### 12.4 Local Verification Condition

For a deterministic, appropriately paired region transition, a simplified bad-state query is:

\[
VC_i=
R_i\land D_i\land T_{C_i}\land T_{A_i}
\land\neg R_{i+1}
\]

If this formula is UNSAT, the encoded local preservation obligation holds.

This is only the local state-preservation check. A complete region proof must also establish:

- Every feasible target path is represented.
- Every relevant target exit is accounted for.
- Source and target observable events match under the refinement relation.
- Exceptional exits are handled.
- The target cannot escape the modeled region unexpectedly.
- Stuttering or multi-step correspondences are justified.
- Progress or termination obligations are satisfied.

### 12.5 Stuttering Simulation

Optimizations can change the number of machine steps corresponding to source steps.

For example:

- One source operation may become several target instructions.
- Several source operations may be folded into one target instruction.
- A loop may be unrolled.
- A function call may be inlined.
- Instructions may be scheduled across source statement boundaries.

The verifier must therefore support a form of weak or stuttering simulation. One target step may correspond to zero, one, or multiple internal source steps, and vice versa, provided observable behavior and progress are preserved.

A stuttering relation alone is not sufficient if it permits the target to stutter forever. A progress measure, fairness condition, or explicit termination argument must exclude forbidden infinite internal stuttering under the chosen termination-sensitive policy.

### 12.6 Cutpoint Discovery

The discovery engine can propose cutpoints using:

- Branch target structure.
- Dominators and postdominators.
- Loop headers and exits.
- Function calls and returns.
- Register and memory dataflow.
- Source control-flow structure.
- Repeated state expressions.
- Candidate state relations.

The discovery engine is untrusted. The verifier proves all cutpoint obligations and path-coverage claims.

### 12.7 Avoiding Incorrect Block Pairing

The verifier must not pair blocks solely by instruction order or source line number.

A source region may map to multiple target blocks, and multiple source regions may map to one target block. The mapping is a candidate relation that must be validated.

If no sound mapping is found, the verifier returns `UNKNOWN` rather than guessing.

---

## 13. Loops and Inductive Invariants

### 13.1 Bounded Verification First

The first implementation should support bounded loop unrolling.

A loop is expanded up to a configured bound. The verifier checks all modeled paths within that bound.

If the loop may execute more iterations than the bound and no separate proof establishes coverage, the result is `UNKNOWN`, not `VERIFIED`.

Bounded verification is useful for early testing, but it is not a complete proof for arbitrary loops.

### 13.2 Inductive Verification

Later, loops should be verified using relational loop invariants.

An invariant relates source and target states at corresponding loop headers:

\[
I(S_C,S_A)
\]

For a source loop and target loop, the invariant must be established initially, preserved across corresponding iterations, and strong enough to prove the exit condition and postcondition.

### 13.3 Three Core Obligations

**Initialization:**

\[
\operatorname{Init}\Rightarrow I
\]

**Preservation:**

\[
I\land\operatorname{Guard}\land T_C\land T_A
\Rightarrow I'
\]

**Exit:**

\[
I\land\neg\operatorname{Guard}\Rightarrow Q
\]

The exact formulation must account for relational control flow, differing loop guards, multiple exits, and stuttering correspondence.

Each implication is checked by asking SAT whether its negation is satisfiable.

### 13.4 Example: Summation Loop

Source:

```c
unsigned sum(unsigned n)
{
    unsigned s = 0;

    for (unsigned i = 0; i < n; ++i)
        s += i;

    return s;
}
```

Suppose a target implementation uses `EAX` for `s`, `ECX` for `i`, and `EDI` for `n`.

A basic relational invariant is:

\[
I:
\begin{cases}
 s_C=\operatorname{EAX}\\
 i_C=\operatorname{ECX}\\
 n_C=\operatorname{EDI}
\end{cases}
\]

Additional facts may be needed to relate flags, memory, and the loop-control branch.

The proof need not derive a closed-form expression for the sum. It can prove that each source iteration and target iteration preserve the correspondence between `s` and `EAX`, `i` and `ECX`, and `n` and `EDI`.

Because `s` is unsigned, the addition is modulo the configured width. The invariant must use that exact arithmetic.

### 13.5 Termination Proofs

Termination-sensitive verification requires a proof that a target cannot diverge on an execution where the source has only a terminating behavior.

A common technique is a ranking function:

\[
V(S)\in\mathbb{N}
\]

such that:

1. `V` is bounded below.
2. The loop guard implies that the next iteration strictly decreases `V`.
3. The arithmetic used to compute `V` cannot wrap in a way that invalidates the decrease proof.

For the example above, a candidate is:

\[
V=n-i
\]

under the loop condition `i < n`, interpreted with the correct unsigned and mathematical relationships. The proof must account for machine-width arithmetic and establish that the decrement measure remains well-founded.

For more complex compiler transformations, source and target loops may have different iteration counts. The verifier may need a relational ranking function or a multi-step simulation measure.

### 13.6 Invariant Discovery

The discovery engine should generate candidate invariants from:

- Matching constants.
- Source variable and target register dataflow.
- Stack-slot relationships.
- Affine equalities.
- Range constraints.
- Bitmask relationships.
- Pointer-offset relationships.
- Memory equality or memory-fragment relations.
- Branch-condition relationships.
- Candidate loop ranking functions.

Example candidates:

```text
C.i == ECX
C.sum == EAX
C.n == EDI
C.ptr == RDI
C.index <= C.length
RSP == entry_RSP - 32
```

These are guesses. Every candidate is checked.

### 13.7 Counterexample-Guided Refinement

A candidate invariant may be too weak. A SAT model for the negated induction obligation may describe an unreachable state rather than a real program counterexample.

The verifier should distinguish:

- A genuine reachable source/target mismatch.
- A failure to prove invariant initialization.
- A failure to prove invariant preservation from the proposed invariant.
- An invariant that admits unreachable states.
- An unsupported or timed-out obligation.

The discovery engine can refine its candidates using counterexample-guided techniques. It cannot label an induction failure as a compiler bug without establishing reachability and a real behavioral mismatch.

---

## 14. Calls, Call Graphs, and Recursion

### 14.1 Direct Calls

The verifier constructs a call graph for the source and target.

For a direct call from function `F` to function `G`:

1. Verify `G` or validate its external contract.
2. Establish `G`'s precondition at the call site in `F`.
3. Apply `G`'s verified postcondition and frame condition.
4. Check the target call sequence and ABI behavior.
5. Continue the proof of `F` using the resulting state relation.

The callee body need not be re-executed symbolically at every call site if its verified contract is sufficient.

### 14.2 Contract Substitution

If a verified callee contract states:

\[
P_G(a,b)\Rightarrow Q_G(r,a,b)
\]

then the caller may substitute the contract at a call site only after proving:

\[
P_F\land\operatorname{Reachable}_{call}
\Rightarrow P_G
\]

The callee's postcondition is then instantiated with the actual arguments and related target state.

### 14.3 Call Graph Example

```text
main
 ├── parse
 │    ├── tokenize
 │    └── parse_expression
 ├── optimize
 └── emit
      └── encode
```

For an acyclic call graph, functions can be verified in a topological order, typically with callees before callers.

### 14.4 Strongly Connected Components

Recursion creates cycles in the call graph.

The verifier should compute strongly connected components (SCCs). Functions in an SCC may call one another recursively or mutually recursively.

An SCC must be verified as a group using explicit mutually dependent contracts, an induction principle, or another sound fixed-point argument.

The verifier must not accept circular reasoning in which `F` assumes `G`'s contract and `G` assumes `F`'s contract without a proof rule that justifies the circularity.

### 14.5 Recursive Termination

If termination is required, recursive calls need a well-founded measure or another valid termination proof.

For mutually recursive functions, the measure may be shared or lexicographically ordered. It must decrease across every recursive cycle covered by the proof.

### 14.6 Function Pointers and Indirect Calls

An indirect call must be handled by:

- Proving the exact possible target set.
- Proving a finite dispatch relation.
- Applying a verified common interface contract.
- Or using an explicit external contract.

If the target set is unresolved, the verifier cannot substitute an arbitrary known function summary.

---

## 15. Memory Model and Object Correspondence

### 15.1 Source and Target Memory Differ

C memory is defined in terms of objects, lifetimes, types, and pointer rules. x86-64 exposes a flat address space with byte-addressable memory.

The verifier needs a relation between source objects and target memory regions.

A source object can be represented conceptually as:

```c
typedef struct {
    ObjectID id;
    BV size;
    unsigned alignment;
    ObjectKind kind;
    Predicate alive;
    Predicate readable;
    Predicate writable;
} SourceObject;
```

A source pointer can be modeled as:

```c
typedef struct {
    ObjectID object;
    BV offset;
    PointerMetadata metadata;
} SourcePointer;
```

The target address is a fixed-width bitvector, normally 64 bits for the selected target.

### 15.2 Address Mapping

A simplified mapping is:

\[
\operatorname{addr}(p)
=
\operatorname{base}(\operatorname{object}(p))
+
\operatorname{offset}(p)
\]

The relation must preserve:

- Object identity where semantically relevant.
- Object bounds.
- Alignment.
- Read and write permissions.
- Lifetime.
- Byte layout.
- Relevant pointer comparisons.
- Relevant pointer representations.

This simple equation is not a complete C pointer-provenance model. The exact supported provenance rules must be specified by the chosen C23 semantic model and implementation profile.

### 15.3 Alias Analysis

The verifier must not assume that differently named pointers are disjoint.

For example:

```c
void f(unsigned *a, unsigned *b)
{
    *a = 10;
    *b = 20;
}
```

If `a` and `b` alias, the final value at the shared location is 20. If they do not alias, two locations are modified.

The verifier must:

1. Prove disjointness where it wants to rely on it.
2. Model aliasing cases explicitly.
3. Or require a non-aliasing precondition and prove that it holds at every relevant call site.

### 15.4 Symbolic Memory Representation

A practical representation uses functional memory expressions:

- `select(M, address)` reads a byte or value.
- `store(M, address, value)` produces an updated memory expression.

A sequence of writes can be represented as nested store expressions. Reading after a write is reduced using read-over-write rules and symbolic address equality.

For bounded objects, the implementation may also use explicitly materialized byte arrays.

### 15.5 Memory Equality with SAT

A complete equality property between two finite-width address spaces can be checked by asking whether there exists an address at which the memories differ:

\[
\exists a:\operatorname{select}(M_C,a)\ne\operatorname{select}(M_A,a)
\]

The address `a` is a symbolic bitvector. A satisfying assignment supplies a witness address; UNSAT means no witness exists within the modeled address and memory semantics.

This avoids explicitly enumerating every 64-bit address. It does not remove the need for a sound memory-expression encoding, a correct source-to-target address relation, or an explicit object/provenance model.

### 15.6 Bounded Allocation

The initial memory model should use bounded or explicitly represented objects. Dynamic allocation should have a configured allocation abstraction or bound.

If the program can allocate an unbounded number of objects and the verifier cannot represent that behavior soundly, it must return `UNKNOWN` or `UNSUPPORTED`.

### 15.7 Padding and Uninitialized Storage

Struct padding, uninitialized bytes, indeterminate values, and object representation require special care.

The verifier must distinguish semantic values from bytes whose values are unspecified or indeterminate under the selected model. It must not force padding bytes to match unless the semantics require it, and it must not ignore bytes that are observably accessed.

### 15.8 Volatile and Atomic Memory

Volatile accesses and atomic operations can be observable. They cannot be reduced to ordinary private memory operations.

They require explicit event semantics. Concurrency additionally requires a memory model for interleavings and ordering. These features are outside the first implementation.

---

## 16. Optimization Compatibility

Compositional validation must not depend on preserving source-level structure.

The target may have been transformed by extensive optimization.

| Optimization | Verification capability required |
|---|---|
| Constant folding | Bitvector equivalence and definedness |
| Dead-code elimination | Observational equivalence and reachability |
| Register allocation | Relational state mapping |
| Instruction scheduling | Dependency and observation preservation |
| Inlining | Expanded semantic correspondence |
| Loop unrolling | Multi-step simulation and invariant mapping |
| Strength reduction | Arithmetic and state-relation proof |
| Tail-call elimination | Stack, ABI, and control-flow relation |
| Vectorization | Lane-level arithmetic and memory semantics |
| Function specialization | Context-sensitive contracts |
| Loop fusion | Relational loop invariants and memory-dependence proof |
| Common-subexpression elimination | Value relation and effect reasoning |

The verifier should implement general relational reasoning. Optimization-specific recognizers are useful for discovering correspondences and invariants, but they must not replace the general proof obligations.

### 16.1 Inlining Example

Source:

```c
unsigned square(unsigned x)
{
    return x * x;
}

unsigned f(unsigned x)
{
    return square(x) + 1;
}
```

The compiler may inline `square` and emit:

```asm
f:
    imul edi, edi
    lea eax, [rdi + 1]
    ret
```

The verifier must compare the inlined target region against the semantics of the source call plus subsequent addition. It must not require a target call to `square` to exist.

### 16.2 Instruction Scheduling

Instructions may move across source statement boundaries when dependencies and observable behavior permit it.

The verifier must reason about data dependencies, memory dependencies, and observable events. Matching source statements to target instructions by line number is insufficient.

### 16.3 Vectorization

Vectorized code may process several source iterations in one target iteration. Verification requires lane-wise arithmetic semantics, tail handling, alignment and bounds reasoning, and a relation between scalar source state and vector target state.

This should be a later feature.

---

## 17. Module Composition and Linking

### 17.1 Translation Units

A module is a translation unit plus its declarations, definitions, imports, exports, and compilation configuration.

A verified module exports contracts and proof identities for externally visible functions and objects.

### 17.2 Module Manifest

A conceptual module record is:

```c
typedef struct {
    ModuleID module;

    SymbolTable exports;
    SymbolTable imports;

    ContractTable guarantees;
    ContractTable requirements;

    LayoutManifest layouts;
    ABIManifest abi;

    ProofBundle proofs;
} VerifiedModule;
```

### 17.3 Linking Obligations

The linker-verification stage checks:

- Symbol resolution.
- Function signature compatibility.
- ABI compatibility.
- Object layout compatibility.
- Global-variable identity and initialization.
- Imported contract satisfaction.
- Relocation correctness.
- Address and section layout assumptions.
- External function assumptions.
- Entry-point correctness.

### 17.4 Assembly, Object, and Executable Boundaries

If the verifier stops at assembly text, it has not established that the assembler, linker, relocation processor, loader, or runtime environment behaved correctly.

There are three possible assurance boundaries:

1. **Compiler-output boundary:** Validate compiler-generated assembly. Assembler and linker are trusted or outside the theorem.
2. **Object boundary:** Validate object-file machine code and relocations. The assembler's output is checked, but linking remains a separate boundary.
3. **Executable boundary:** Validate final executable bytes, relocation results, entry point, and relevant load-time assumptions.

The project's reported theorem must name the boundary it actually checks.

---

## 18. Proof Graph and Certificate Composition

### 18.1 Proof Graph

The complete verification result is a directed proof-dependency graph.

A simplified structure is:

```text
Program theorem
  |
  +-- Module A theorem
  |     |
  |     +-- Function 1 contract
  |     |     +-- SAT proof obligations
  |     +-- Function 2 contract
  |           +-- SAT proof obligations
  |
  +-- Module B theorem
        |
        +-- Function 3 contract
              +-- SAT proof obligations
```

A proof node records the claim, inference rule, dependencies, and local certificate.

```c
typedef struct {
    ProofID id;
    Claim claim;

    ProofID *dependencies;
    size_t dependency_count;

    Certificate certificate;
    ProofRule rule;
} ProofNode;
```

### 18.2 Proof Rules

The proof kernel should implement a small explicit set of composition rules, such as:

- Primitive instruction-semantic correctness.
- Primitive source-operation semantics.
- Sequential composition.
- Conditional branch composition.
- Region simulation.
- Function-contract application.
- Frame-condition composition.
- Loop induction.
- Recursive-component induction.
- Module contract linking.
- Whole-program composition.

The exact inference rules should be specified formally before implementation. The checker must reject any proof graph that relies on an unknown or unsupported rule.

### 18.3 Cycles in the Proof Graph

Ordinary proof dependencies should form a directed acyclic graph.

Recursive program components may require cyclic semantic dependencies, but these must be represented through an explicit induction or fixed-point proof rule. A raw cycle in the dependency graph must never be treated as a valid proof.

### 18.4 Whole-Program Acceptance

A whole-program result is accepted only when:

- Every local obligation is checked.
- Every contract dependency is valid.
- Every precondition is discharged.
- Every required frame and effect condition is established.
- Every path and exit relevant to the theorem is covered.
- Every recursion and loop proof is justified.
- Every external assumption is listed.
- The final composition rule is checked.

---

## 19. Incremental Verification and Proof Caching

### 19.1 Content-Addressed Proofs

Each verified component receives an identity derived from every input that can affect its proof.

A conceptual hash is:

\[
H=\operatorname{Hash}(
C,A,Contracts,Dependencies,Semantics,ABI,Options,Environment
)
\]

The hash must include the exact source and target content, relevant preprocessor output or preprocessing manifest, language configuration, target features, ABI, semantic-model version, contract assumptions, and dependency identities.

### 19.2 Cache Layout

```text
cache/
├── functions/
│   ├── 8f32a1.proof
│   ├── b73e91.proof
│   └── c902de.proof
├── contracts/
├── regions/
├── modules/
└── manifests/
```

### 19.3 Invalidation

When a function changes:

1. Its source/target identity changes.
2. Its local proof is invalidated.
3. Its exported contract is reconsidered.
4. Dependent proofs are invalidated if their assumptions, contract identity, or required guarantees changed.
5. Independent proofs may be reused if their full dependency identities remain identical.

A function implementation may change while preserving a contract. In that case, callers may retain their proofs if they depend only on the unchanged verified contract and the contract's identity and assumptions remain valid.

### 19.4 Cache Trust

The cache is not trusted storage.

Before a cached proof is accepted, the verifier must check:

- The proof bundle is bound to the current inputs.
- Every dependency identity matches.
- The certificate passes the independent checker.
- The semantic and ABI versions match.
- The contract assumptions are unchanged.

A cache hit is a request to revalidate an existing proof artifact, not permission to skip checking it.

---

## 20. Discovery, Proof, and Checking Engines

The architecture separates three responsibilities.

### 20.1 Discovery Engine

The discovery engine proposes:

- Source-to-target function correspondences.
- Basic-block and region mappings.
- State relations.
- Contracts.
- Read and write footprints.
- Loop invariants.
- Ranking functions.
- Call targets.
- Cutpoints.
- Proof decompositions.

It can use heuristics and may be wrong. It is not part of the trusted correctness argument except insofar as its outputs are checked.

An AI-assisted discovery engine could eventually suggest invariants or mappings. Such suggestions have exactly the same status as any other heuristic proposal: untrusted until proved.

### 20.2 Proof Engine

The proof engine:

- Instantiates semantic transition systems.
- Builds relational verification conditions.
- Converts bitvector and memory expressions into Boolean circuits.
- Converts circuits into CNF.
- Runs the SAT solver.
- Extracts counterexample candidates.
- Produces UNSAT certificates.

It may be optimized, parallelized, or replaced, provided its results remain subject to the trusted checking path.

### 20.3 Trusted Checker

The trusted checker:

- Checks SAT proof certificates.
- Validates proof-graph structure.
- Validates every composition-rule application.
- Checks contract identities and dependency links.
- Checks the correspondence between checked formulas and proof claims, either directly or through a small trusted encoding kernel.

The checker should be intentionally small and conservative.

### 20.4 Trusted Computing Base

At minimum, the initial trusted computing base includes:

- C23 parser and type/semantic interpretation, or a separately checked representation of their results.
- Target instruction decoder/parser and semantic interpretation.
- Source-to-target state-relation and obligation generator.
- Circuit and CNF encoding path.
- Proof-certificate checker.
- Composition-rule checker.
- Configuration and manifest validation.

The SAT search engine itself need not be trusted if all UNSAT results are independently checked and SAT models are replayed. However, the encoding and theorem-to-formula connection must still be trusted or independently checked.

A later design may reduce this trusted base with a small proof kernel that checks a more primitive semantic proof representation.

---

## 21. Proposed Project Structure

```text
c23verify/
├── src/
│   ├── frontend/
│   │   ├── c23/
│   │   │   ├── lexer.c
│   │   │   ├── preprocessor.c
│   │   │   ├── parser.c
│   │   │   ├── declarations.c
│   │   │   ├── types.c
│   │   │   ├── conversions.c
│   │   │   ├── layout.c
│   │   │   └── semantics.c
│   │   └── x86_64/
│   │       ├── asm_parser.c
│   │       ├── decoder.c
│   │       ├── instruction_table.c
│   │       ├── abi.c
│   │       └── relocations.c
│   ├── semantics/
│   │   ├── c_state.c
│   │   ├── c_memory.c
│   │   ├── c_definedness.c
│   │   ├── isa_state.c
│   │   ├── isa_memory.c
│   │   ├── arithmetic.c
│   │   ├── flags.c
│   │   └── observations.c
│   ├── symbolic/
│   │   ├── values.c
│   │   ├── state.c
│   │   ├── execute_c.c
│   │   ├── execute_isa.c
│   │   ├── memory.c
│   │   ├── paths.c
│   │   └── traces.c
│   ├── composition/
│   │   ├── contract.c
│   │   ├── summary.c
│   │   ├── correspondence.c
│   │   ├── cutpoint.c
│   │   ├── region.c
│   │   ├── invariant.c
│   │   ├── induction.c
│   │   ├── callgraph.c
│   │   ├── scc.c
│   │   ├── frame.c
│   │   ├── progress.c
│   │   └── linking.c
│   ├── circuit/
│   │   ├── dag.c
│   │   ├── gates.c
│   │   ├── simplify.c
│   │   ├── bitvector.c
│   │   ├── memory_expr.c
│   │   └── cnf.c
│   ├── sat/
│   │   ├── solver.c
│   │   ├── propagate.c
│   │   ├── analyze.c
│   │   ├── branching.c
│   │   ├── restart.c
│   │   ├── clauses.c
│   │   ├── model.c
│   │   └── proof_log.c
│   ├── proof/
│   │   ├── certificate.c
│   │   ├── certificate_check.c
│   │   ├── graph.c
│   │   ├── rules.c
│   │   ├── manifest.c
│   │   └── replay.c
│   ├── cache/
│   │   ├── identity.c
│   │   ├── store.c
│   │   └── invalidate.c
│   ├── diagnostics/
│   │   ├── counterexample.c
│   │   ├── unsupported.c
│   │   └── report.c
│   └── main.c
├── include/
├── tests/
│   ├── parser/
│   ├── c23_semantics/
│   ├── isa_semantics/
│   ├── circuits/
│   ├── cnf/
│   ├── sat/
│   ├── proof_checker/
│   ├── contracts/
│   ├── composition/
│   ├── loops/
│   ├── memory/
│   ├── abi/
│   ├── integration_valid/
│   ├── integration_invalid/
│   └── undefined_behavior/
├── examples/
├── docs/
├── Makefile
└── README.md
```

All modules are implemented internally in C23. The project should not depend on LLVM, GCC internals, Z3, an external SAT solver, parser generators, or third-party runtime libraries.

A no-third-party policy does not imply that the verifier must avoid the operating system or compiler used to build it. Those are environmental assumptions that must be documented. The verifier's own trusted runtime should remain small and auditable.

---

## 22. Command-Line Interface

### 22.1 Basic Invocation

```sh
c23verify source.c output.s
```

### 22.2 Explicit Configuration

A fuller interface should allow the target, ABI, preprocessing mode, source profile, and verification policy to be specified:

```sh
c23verify \
    --source source.c \
    --assembly output.s \
    --target x86_64 \
    --abi sysv-amd64 \
    --c-standard c23 \
    --profile initial-integer-subset \
    --termination-sensitive \
    --proof-output proofs/
```

The exact option names are provisional.

### 22.3 Successful Output

```text
Target: x86_64
ABI: System V AMD64
Language: C23
Profile: initial-integer-subset

Function: add
  Source semantics: supported
  Target semantics: supported
  Entry relation: proved
  Return value: proved
  Memory frame: proved
  ABI obligations: proved
  Termination: proved
  SAT result: UNSAT
  Certificate: accepted

Program composition: proved

VERIFIED
```

### 22.4 Counterexample Output

```text
Function: add
Obligation: return-value equivalence
SAT result: SAT

Counterexample:
  a = 0x00000001
  b = 0x00000001

Source return: 0x00000002
Target return: 0x00000000

FAILED
```

The values above are illustrative, not results from an implemented verifier.

### 22.5 Result States

The verifier must distinguish at least:

| Status | Meaning |
|---|---|
| `VERIFIED` | Every obligation required by the selected theorem was proved and checked |
| `FAILED` | A real counterexample to the selected correctness claim was established |
| `UNKNOWN` | The tool could not decide an obligation, for example due to resource limits or an insufficient invariant |
| `UNSUPPORTED` | The program uses a construct or semantic feature outside the implemented model |
| `INVALID_PROOF` | A proof certificate or proof graph failed independent checking |
| `CONFIGURATION_ERROR` | The target, ABI, source profile, or compilation manifest is inconsistent or incomplete |

`UNKNOWN`, `UNSUPPORTED`, `INVALID_PROOF`, and `CONFIGURATION_ERROR` must never be reported as success.

---

## 23. Verification Algorithm

A high-level algorithm is:

```c
VerifyResult verify_program(Source *src, Assembly *asm_)
{
    Manifest manifest = load_and_validate_manifest();

    ParsedSource parsed_src = parse_and_validate_c23(src, manifest);
    ParsedTarget parsed_asm = parse_and_validate_target(asm_, manifest);

    SourceCFG source_cfg = build_source_cfg(parsed_src);
    TargetCFG target_cfg = build_target_cfg(parsed_asm);

    CallGraph graph = build_call_graph(source_cfg, target_cfg);
    SCCList components = compute_scc(graph);

    for (size_t i = 0; i < components.count; ++i) {
        Component *component = &components.items[i];

        ContractSet contracts =
            discover_candidate_contracts(component);

        Mapping mapping =
            discover_candidate_correspondence(component, contracts);

        ObligationSet obligations =
            generate_component_obligations(
                component, mapping, contracts, manifest);

        for (size_t j = 0; j < obligations.count; ++j) {
            ProofResult result = prove_and_check(obligations.items[j]);

            if (result.status != PROOF_VALID)
                return make_report(result);
        }

        register_verified_component(component, contracts);
    }

    ProofResult global = verify_global_composition();

    if (global.status != PROOF_VALID)
        return make_report(global);

    return VERIFIED;
}
```

This is architectural pseudocode, not a complete executable algorithm. The implementation must define precise rules for recursive SCCs, region mappings, environment effects, progress, and the global theorem.

---

## 24. End-to-End Self-Hosting Compiler Validation

### 24.1 Bootstrap Scenario

Let:

- `C_src` be the source code of the compiler.
- `C_0` be an initial compiler executable.
- `C_1` be the executable produced by compiling `C_src` with `C_0`.
- `C_2` be the executable produced by compiling `C_src` with `C_1`.

The verifier validates the assembly or executable produced at each stage against the compiler source under the specified environment.

A simplified process is:

```text
Compiler source (C23)
        |
        v
Untrusted bootstrap compiler
        |
        v
Generated assembly / executable
        |
        v
Compositional translation validator
        |
        v
Validated compiler executable
        |
        v
Self-compilation
        |
        v
New generated assembly / executable
        |
        v
Validate again
```

### 24.2 What This Establishes

If the verifier proves that a particular compiler executable refines its C23 source implementation, then the executable's behavior is validated for the modeled language subset and environment.

That result does not automatically prove that the compiler implements a correct translation algorithm for every C23 input program.

### 24.3 Two Different Theorems

**Executable correctness:**

\[
\operatorname{Beh}(C_{binary})
\subseteq
\operatorname{Beh}(C_{source})
\]

**Compiler correctness:**

\[
\forall P,\quad
\operatorname{Beh}(C_{binary}(P))
\subseteq
\operatorname{Beh}(P)
\]

The first theorem is a translation-validation result for one compiler executable. The second is a universal compiler-correctness result and requires a separate proof of the compiler's translation algorithm, including its handling of all programs in the claimed domain.

### 24.4 Bootstrap Trust

The verifier must document:

- How the initial verifier binary was built.
- Which compiler built it.
- Whether the verifier itself was validated.
- Which parts of the host runtime are trusted.
- Whether the assembler and linker are trusted or separately checked.
- Which hardware and operating-system assumptions are outside the theorem.

Self-hosting reduces dependence on an external implementation toolchain, but it does not eliminate the need for a trustworthy initial seed or proof kernel.

---

## 25. Soundness Theorem and Acceptance Criteria

### 25.1 Desired Theorem

The project should be organized around a theorem of the following form:

\[
\boxed{
\operatorname{Check}(P,A,E,\pi)=\text{true}
\Rightarrow
A\sqsubseteq_E P
}
\]

where:

- `P` is the C23 source program.
- `A` is the target assembly or binary, according to the selected validation boundary.
- `E` is the complete implementation, ABI, target, and environment manifest.
- `\pi` is the proof bundle.
- `\sqsubseteq_E` is the selected behavioral-refinement relation.

The theorem is conditional on the correctness of the trusted semantic foundations and the validity of the environment assumptions.

### 25.2 Required Acceptance Conditions

The verifier may report `VERIFIED` only if:

1. The source was parsed and typed under the declared C23 profile.
2. All source semantic operations used by the program are modeled.
3. All target instructions and instruction forms are modeled.
4. The target and ABI configuration are complete and consistent.
5. Initial source and target states are related.
6. All relevant paths and exits are covered.
7. Every local relational obligation is proved.
8. Every call precondition is discharged.
9. Every used function contract is verified or explicitly trusted as external.
10. Every memory read, write, and frame condition is soundly modeled.
11. Every loop proof is complete under the selected bounded or inductive policy.
12. Every recursive proof has a valid induction or fixed-point rule.
13. Observable events are preserved.
14. Termination obligations are satisfied under the selected policy.
15. ABI obligations are proved.
16. All proof certificates pass independent checking.
17. The proof graph composes to the whole-program theorem.
18. No unsupported construct remains in the claimed verification scope.
19. Every external assumption is reported.
20. The validated artifact identity matches the artifact being accepted.

### 25.3 Soundness Versus Completeness

The verifier is intended to be sound, not complete.

- **Soundness:** If it accepts, the stated theorem holds under the trusted assumptions.
- **Completeness:** If the theorem holds, the verifier always finds a proof.

The project does not require completeness. There will be correct compilations that the verifier cannot prove because it cannot discover a sufficiently strong invariant, cannot find a correspondence, or exceeds its resource limits.

Those cases must produce `UNKNOWN`, not false acceptance or an unsupported claim of compiler failure.

---

## 26. Testing and Validation Strategy

The verifier itself is complex enough that it needs an extensive testing strategy.

### 26.1 Primitive Semantics Tests

Exhaustively test small bit widths where possible.

For example:

- 1-bit and 2-bit adders.
- Small-width multiplication.
- Signed and unsigned comparisons.
- Shifts at boundary counts.
- Sign and zero extension.
- Truncation.
- Register sub-width writes.
- Flag computations.

Compare circuit results against simple concrete reference functions.

### 26.2 Differential Semantic Tests

For each supported source and target operation:

1. Generate random concrete states.
2. Evaluate the concrete semantics.
3. Evaluate the symbolic circuit under the same assignment.
4. Compare results.
5. Include boundary and adversarial cases.

This is testing, not a substitute for a proof of the encoder.

### 26.3 SAT Solver Tests

Test:

- Satisfiable formulas with known models.
- Unsatisfiable formulas with known proofs.
- Contradictory unit clauses.
- Long propagation chains.
- Conflicts requiring nonchronological backtracking.
- Restarts.
- Learned-clause deletion.
- Assumptions.
- Incremental use.
- Malformed CNF inputs.
- Proof-log generation and independent checking.

### 26.4 Proof Checker Tests

The checker must be tested with:

- Valid certificates.
- Truncated certificates.
- Invalid references.
- Incorrect formula hashes.
- Altered clauses.
- Missing proof steps.
- Malformed proof graphs.
- Circular dependencies without an induction rule.
- Invalid composition-rule applications.

### 26.5 Valid Translation Tests

Create pairs where source and assembly are intentionally equivalent:

- Constant returns.
- Integer addition and subtraction.
- Comparisons and branches.
- Simple loops.
- Direct calls.
- Register allocation variations.
- Stack spills.
- Inlining.
- Constant propagation.
- Strength reduction, when supported.

### 26.6 Invalid Translation Tests

Create target programs with deliberate semantic errors:

- Wrong return register.
- Incorrect arithmetic width.
- Missing zero extension.
- Incorrect signed comparison.
- Wrong branch condition.
- Corrupted callee-saved register.
- Incorrect stack restoration.
- Missing memory write.
- Extra memory write.
- Incorrect call argument.
- Wrong loop bound.
- Incorrect flag use.

The verifier should find concrete counterexamples wherever the error is within the supported model.

### 26.7 Undefined-Behavior Tests

Ensure that the verifier:

- Does not require preservation of undefined source executions.
- Does not ignore defined paths merely because another path has UB.
- Correctly models signed overflow and division constraints.
- Correctly rejects unsupported pointer and lifetime cases.
- Does not treat implementation-defined behavior as universally fixed without a manifest entry.

### 26.8 Metamorphic Tests

Useful transformations include:

- Renaming local variables.
- Reordering independent instructions.
- Spilling and reloading registers.
- Replacing an instruction sequence with an equivalent sequence.
- Inlining a verified callee.
- Splitting or merging basic blocks.
- Adding semantically irrelevant internal instructions.

The verifier should remain capable of finding a valid correspondence even when the source and target structures differ.

---

## 27. Failure Handling and Diagnostics

The verifier must separate semantic failure from proof-search failure.

### 27.1 Confirmed Counterexample

A confirmed counterexample requires:

- A satisfying assignment for the relevant bad-state formula.
- A valid source-defined execution condition.
- A valid target execution under the target model.
- A demonstrated observable mismatch or violated required relation.
- Counterexample replay or equivalent validation where possible.

### 27.2 Failed Invariant

A SAT model for an invariant-preservation query may describe a state allowed by an overly weak invariant but not reachable from the function entry.

This is a proof failure, not necessarily a compiler defect.

The report should say that the invariant was insufficient or that the obligation was not proved.

### 27.3 Unsupported Semantics

If the program uses an unsupported instruction or source construct, report:

- Exact location.
- Construct or instruction form.
- Required semantic feature.
- Which proof obligations were not generated.
- Why the whole-program theorem cannot be claimed.

### 27.4 Resource Exhaustion

Timeouts, memory limits, clause limits, and unrolling limits produce `UNKNOWN`.

The report should identify the exhausted resource and affected proof obligations.

### 27.5 Invalid Certificate

An invalid certificate produces `INVALID_PROOF`. It must not be converted into `FAILED` because the program may be correct; the proof artifact is invalid.

---

## 28. Development Roadmap

The roadmap prioritizes a sound, end-to-end integer subset before expanding semantic coverage.

### Phase 1: Boolean Circuit Core

Deliverables:

- Boolean DAG representation.
- Gate construction.
- Structural hashing.
- Constant simplification.
- Fixed-width bitvectors.
- Adders, subtractors, comparisons, shifts, extensions, and truncations.
- Unit tests and concrete cross-checks.

### Phase 2: CNF and SAT Solver

Deliverables:

- Tseitin encoding.
- CNF representation.
- CDCL solver.
- Two-watched literals.
- First-UIP learning.
- Branching heuristic.
- Restarts.
- Model extraction.
- Proof logging.
- Independent proof checker.

### Phase 3: Restricted C23 Frontend

Deliverables:

- Lexer and parser for the initial subset.
- Type checker.
- Integer promotions and conversions.
- Definedness conditions.
- Typed expression semantics.
- Function and basic control-flow representation.

### Phase 4: x86-64 Semantics

Deliverables:

- Assembly parser for supported instructions.
- Register file.
- Subregister semantics.
- Flags.
- Arithmetic and branch instructions.
- Function entry and return.
- Initial ABI checking.

### Phase 5: Single-Function Translation Validation

Deliverables:

- Symbolic execution of simple C functions.
- Symbolic execution of matching assembly.
- Entry-state relation.
- Return-value mismatch formula.
- Basic ABI and memory-frame checks.
- Counterexample extraction.
- End-to-end valid and invalid examples.

### Phase 6: Contracts and Frame Conditions

Deliverables:

- Function-contract representation.
- Read/write footprints.
- Definedness conditions.
- Return and memory postconditions.
- Contract certificates.
- Contract application at direct calls.

### Phase 7: Call Graph Composition

Deliverables:

- Call graph.
- Callee-first verification for acyclic graphs.
- Precondition discharge.
- Summary substitution.
- External contract representation.

### Phase 8: Relational Cutpoints

Deliverables:

- Source and target control-flow graphs.
- Candidate block/region mapping.
- Relational cutpoint conditions.
- Local preservation obligations.
- Path coverage checks.
- Stuttering or multi-step correspondence support.

### Phase 9: Bounded Loops

Deliverables:

- Loop detection.
- Configurable unrolling.
- Bound coverage tracking.
- Correct `UNKNOWN` behavior when the bound is insufficient.

### Phase 10: Inductive Loop Verification

Deliverables:

- Loop invariants.
- Initialization, preservation, and exit obligations.
- Ranking functions.
- Termination checks.
- Candidate invariant discovery.
- Counterexample-guided refinement.

### Phase 11: Recursion

Deliverables:

- SCC decomposition.
- Mutually recursive contracts.
- Induction rules.
- Recursive termination measures.
- Proof-graph representation for justified recursive dependencies.

### Phase 12: Memory and Pointers

Deliverables:

- Object-based source memory.
- Flat target address memory.
- Address correspondence.
- Loads and stores.
- Object bounds and alignment.
- Aliasing cases.
- Frame conditions.
- Bounded allocation model.

### Phase 13: Modules and Linking

Deliverables:

- Module manifests.
- Imported and exported contracts.
- Global objects.
- Symbol resolution.
- Relocation checks.
- Whole-program composition.

### Phase 14: Proof Caching

Deliverables:

- Content-addressed proof identities.
- Dependency tracking.
- Safe proof reuse.
- Invalidation.
- Incremental verification reports.

### Phase 15: Self-Hosting Compiler Validation

Deliverables:

- Compile the verifier or a supported compiler implementation with an untrusted compiler.
- Validate the resulting assembly or binary.
- Validate bootstrap generations.
- Document the remaining trusted bootstrap assumptions.

### Later Extensions

Potential later work:

- Full pointer-provenance semantics.
- Structs, unions, and bit-fields.
- Floating-point semantics.
- Vector instructions and vectorized loops.
- Atomics and concurrency.
- Function pointers and indirect-call analysis.
- More complete C23 preprocessing.
- Binary and executable validation.
- Stronger proof-kernel reduction.
- Universal compiler-correctness proofs for a restricted compiler implementation.

---

## 29. Initial Frozen Specification

The first end-to-end release should use the following constraints.

| Category | Initial decision |
|---|---|
| Implementation language | C23 |
| External dependencies | None |
| Verification method | SAT-based translation validation |
| Target | x86-64 |
| ABI | System V AMD64 |
| Source language | Explicit restricted C23 subset |
| Integer widths | Target-configured 8, 16, 32, and 64 bits where applicable |
| Floating point | Unsupported initially |
| Pointers | Deferred until object/address relation is implemented |
| Memory | Initially scalar locals and explicitly bounded objects |
| Control flow | Branches and bounded loops initially |
| Calls | Direct calls with verified contracts |
| Recursion | Unsupported until SCC induction rules exist |
| Concurrency | Unsupported |
| SAT solver | Native CDCL implementation |
| UNSAT proof | DRAT/LRAT or another fully specified format |
| Certificate checking | Independent in-project checker |
| Proof decomposition | Function contracts, then relational cutpoints |
| Failure behavior | Explicit `UNKNOWN` / `UNSUPPORTED` |
| Correctness claim | Only the semantics and environment actually modeled |

The first milestone is not full C23 verification. It is a small, correct, end-to-end verifier that can prove a restricted C function equivalent to its x86-64 assembly and reject deliberately incorrect translations.

---

## 30. Core Design Principles

The following principles govern the entire implementation.

1. **The compiler is untrusted.** No compiler optimization or internal representation is accepted as a correctness argument.
2. **The target semantics are explicit.** Every supported instruction has exact modeled effects.
3. **The source semantics are explicit.** C23 types, conversions, definedness, memory, and observable behavior are modeled under a recorded implementation profile.
4. **Contracts are the unit of composition.** A caller may rely only on a verified contract whose precondition it establishes.
5. **State correspondence is relational.** Source variables do not need to map one-to-one to target registers or memory slots.
6. **Cutpoints are proved, not guessed.** Discovery may propose them; proof obligations validate them.
7. **Loops require invariants or complete bounds.** An unrolling limit is never mistaken for a termination proof.
8. **Recursion requires an explicit rule.** Circular assumptions cannot certify one another.
9. **Memory effects are first-class.** Aliasing, object lifetime, bounds, alignment, and frame conditions cannot be ignored.
10. **Refinement is the correctness direction.** The target may choose among source-permitted behaviors but cannot introduce forbidden behavior.
11. **SAT results are not self-authenticating.** UNSAT certificates are independently checked, and the encoding path remains part of the soundness argument.
12. **Discovery is untrusted.** Heuristics and AI-generated suggestions cannot declare a proof valid.
13. **Caching is checked.** A cached certificate is tied to exact inputs and dependencies and is revalidated before acceptance.
14. **Unsupported means unsupported.** Missing semantics never become implicit assumptions.
15. **Unknown is not verified.** Resource limits, failed invariants, and incomplete bounds produce inconclusive results.
16. **The theorem is scoped.** The verifier reports exactly which source, target, ABI, environment, and executable boundary it checked.

The final objective is a proof-producing, compositional C23-to-machine-code translation validator. Its value comes not from claiming to understand every possible C program immediately, but from making every accepted result traceable to explicit semantics, local proof obligations, checked certificates, and a sound composition theorem.
