# spaceyC — Compiler and Language Design Specification

**Document:** `spaceyC Design Specification`  
**Version:** 0.6  
**Status:** Low-memory compiler, target-described online allocation, aggressive incrementality, and `reggolloc` linker revision  
**Implementation language:** C23  
**Initial host:** Linux x86-64  
**Initial target:** x86-64 System V ABI, ELF64  
**Assembler output:** GNU assembler, Intel syntax  
**Memory objective:** structurally small working state; KiB-scale targets where practical, measured and never hard-capped

---

## 0. Purpose and design contract

spaceyC is a C compiler designed around extremely low compiler memory usage, direct target-code generation, and aggressive incrementality. Its working state is kept proportional to information the compiler genuinely needs to retain. The compiler is intended to be self-hosted: its implementation is written in C23 and, after the required language subset is implemented, spaceyC must compile its own source.

The central constraints are:

1. **No AST.** The parser does not construct or retain an abstract syntax tree.
2. **No architecture-neutral IR.** The compiler does not construct a second, architecture-neutral representation of the program.
3. **Direct target emission.** Parsing and semantic analysis select and emit concrete target instructions as soon as enough semantic information is available.
4. **One canonical instruction stream.** Each function has one serialized stream of concrete target instructions. Optimizations modify that stream in place. The compiler does not keep pre- and post-optimization copies.
5. **Memory proportional to actual need.** The compiler avoids whole-program and whole-function RAM structures. Temporary storage grows only when the input or an enabled algorithm genuinely requires it.
6. **Small-state optimizer algorithms.** Initial optimization passes use a fixed amount of state with respect to instruction-count growth wherever possible. Their RAM use is derived from active rules, target machine state, and I/O strategy, not from function length.
7. **Measured memory objective.** Ordinary optimizer and linker working sets should be small, with KiB-scale targets where practical. This is an engineering objective, not a compile-time cap, runtime ceiling, or correctness condition.
8. **No unnecessary optimizer history.** The initial optimizer does not build SSA form, register-version chains, def-use chains, whole-function instruction arrays, or multiple live versions of function code.
9. **Target-described resource allocation.** Generic register allocation and instruction selection contain no hardcoded architectural register names, candidate lists, priority orders, register counts, alias rules, or ABI assumptions. Target facts come from versioned target descriptions.
10. **Online instruction selection.** Instruction selection occurs during expression reduction. It does not retain expression trees, instruction-selection DAGs, candidate instruction sequences, or dynamic-programming tables.
11. **No duplicated ownership state.** Existing live expression-value descriptors are the authoritative records of temporary-value locations. The baseline allocator does not maintain a second register-ownership table.
12. **Arena-owned dynamic allocation.** Dynamic compiler-owned memory is acquired through `scstd` arenas or explicitly specified disk-backed stores. Individual object deallocation is prohibited for arena-owned objects.
13. **Automatic region reuse.** Scratch memory is rewound or reset at explicit lifetime boundaries. Arena blocks and reusable buffers are reused before requesting more memory from the operating system.
14. **Streaming and change incrementality.** Every subsystem processes data in bounded units and, where meaningful, reuses unchanged results after verifying dependencies.
15. **Disk-backed persistent state.** Persistent build databases, large indexes, linker metadata, and input-proportional analysis tables are not loaded in full into RAM.
16. **Conservative invalidation.** Cached results are reused only when all relevant dependencies and configuration identities are verified. Missing or uncertain dependency information causes a conservative rebuild.
17. **Graceful resource failure.** Optional optimization and cache acceleration may be skipped when workspace or temporary storage cannot be acquired. Required compilation and linking work must fail cleanly rather than truncate state or miscompile.
18. **No hidden allocation.** Compiler code must not call general-purpose heap APIs or use unreviewed library routines that may allocate internally.
19. **Transactional outputs.** Failed builds and links never publish partial or mixed-version outputs. The last successfully published artifact remains intact until a replacement has been validated.
20. **Proof-oriented correctness.** Optimizations, selection rules, allocator constraints, and linker transformations require explicit preconditions and formal or mechanically checked correctness arguments appropriate to their semantic scope.

The phrase *no IR* means no second, architecture-neutral representation of the program. It does **not** prohibit compact semantic metadata, parser state, type descriptors, symbol records, target-description tables, incremental dependency records, or records for actual target instructions. The concrete instruction stream is the target program being emitted, not a machine-independent IR.

### 0.1 Normative language

The terms **MUST**, **MUST NOT**, **SHOULD**, **SHOULD NOT**, and **MAY** express requirements:

- **MUST / MUST NOT:** required for conformance to this design.
- **SHOULD / SHOULD NOT:** default requirement; deviations require a documented reason.
- **MAY:** optional.

### 0.2 Scope of this version

Version 0.6 retains the v0.5 C23-subset, arena, preprocessor, fixup, instruction-spool, DCE, escape-analysis, and Lean-verification contracts, while adding target-described online register allocation, reduction-time instruction selection, aggressive incremental compilation, and the `reggolloc` linker.

This document is an implementation specification for a staged compiler and linker. It does not claim complete C23, ELF, ABI, or GNU-linker conformance. The authoritative C language specification is ISO/IEC 9899:2024. A feature is supported only when its syntax, constraints, semantics, target representation, diagnostics, and tests are implemented. A token being recognized is not the same as a language feature being supported.

The compiler MUST reject or explicitly diagnose unsupported constructs. It MUST NOT silently reinterpret them, silently ignore attributes or qualifiers that affect semantics, or emit code with guessed semantics. The linker MUST reject unsupported object types, relocation forms, symbol semantics, and output modes rather than silently ignoring them.

### 0.3 Corrections and superseding decisions

The following decisions supersede conflicting statements in earlier drafts:

1. Local DCE and cross-block DCE are separate algorithms with separate optimization levels.
2. Cross-block DCE MAY use a disk-backed basic-block summary table. This stores analysis metadata, not another copy or version of the instruction stream.
3. The canonical target-instruction spool remains the only program-code representation used by the optimizer.
4. Macro replacement tokens own the spelling/literal data they need; they MUST NOT retain pointers into source mappings that may be unmapped.
5. Arena marks are arena-identified, generation-checked, strictly LIFO checkpoints. A stale, copied, or out-of-order mark MUST be rejected.
6. A resettable buffer preserves and reuses its allocated chunk chain. Clearing its head pointer and orphaning chunks is forbidden.
7. Code generation has explicit fixup/finalization stages for labels, branches, switch dispatch, stack-frame patches, and static definitions.
8. DCE uses exact target register-resource and flag effects. `mov eax, eax` is not a no-op because a 32-bit GPR write zero-extends the upper half of the corresponding 64-bit register.
9. The compiler's `scstd` is distinct from the C standard library available to compiled programs.
10. No hard-coded global optimizer, compiler, allocator, or linker byte budget is permitted. Resource limits may be user-configurable operational safeguards, but they MUST NOT truncate semantic state or change correctness.
11. The target instruction record contains three explicit operand slots; its serialized size is checked against the natural C ABI layout rather than forced with packed structures.
12. Function-exit liveness includes ABI-preserved state and the restored stack pointer, not only the C return-value location.
13. Final user-visible output is written transactionally to a same-directory temporary file and published only after successful completion.
14. Local DCE is conservative overwritten-definition elimination; true cross-block dead-value removal belongs to the separate disk-backed analysis.
15. Escape analysis is a proof-producing analysis, not an optimization by itself; its results may enable later transformations but never justify them without separate legality proofs.
16. Initial escape analysis uses a compact, flow-insensitive union-find connection model, with no points-to sets, graph-edge list, SSA, or def-use chains.
17. Escape-analysis state is function-local and released at function completion; optional interprocedural summaries retain only compact parameter effects.
18. `-O0` through `-O3` are cumulative optimization profiles. Language mode, hosted/freestanding mode, output mode, target/ABI, diagnostics, and optimization level are orthogonal.
19. Generic `malloc`-to-stack promotion is not enabled by `-O3`; allocation failure and allocator observability must first be handled by an explicit legality proof.
20. Generic register allocation MUST be target-described. It MUST NOT contain hardcoded architectural register names, fixed candidate lists, fixed priority orders, or assumptions about a fixed register count.
21. The active expression-value descriptors are the baseline authoritative record of temporary-value locations. A duplicate register-ownership table is forbidden in the baseline allocator.
22. Instruction selection is single-pass and reduction-time. It MUST NOT construct or retain expression trees, instruction-selection DAGs, alternative instruction sequences, or dynamic-programming tables.
23. Every subsystem distinguishes streaming incrementality from change incrementality. Streaming alone does not satisfy the v0.6 incremental contract.
24. Incremental artifacts are reused only after verifying source, dependency, compiler, target, ABI, language-mode, optimization, debug, and relevant tool-version identities.
25. The persistent build database and linker indexes are disk-backed. They MUST NOT require a RAM representation proportional to the entire project.
26. A full recompilation or relink is an acceptable conservative fallback when incremental reuse or layout adjustment cannot be proven safe. Incorrect incremental reuse is forbidden.
27. `reggolloc` is a separate executable sharing `scstd`. Its initial profile is ELF64 x86-64 static non-PIE linking for an explicitly supported relocatable-object subset. Dynamic linking and general GNU linker compatibility are later work.

### 0.4 Change summary

Compared with v0.5, this revision replaces the fixed register candidate/ownership approach with target-described resource allocation over existing live `SC_Value` descriptors. It adds online instruction selection, persistent dependency identities, function-level reuse, disk-backed incremental metadata, and a separate low-memory ELF64 static linker named `reggolloc`. Unchanged v0.5 language, preprocessing, arena, optimizer, escape-analysis, and proof requirements remain in force except where an explicit v0.6 replacement appears below.

# 1. Language and platform profile

## 1.1 Language standard

The long-term source-language target is **ISO/IEC 9899:2024 (C23)**. The initial implementation is a documented subset of C23.

| Mode | Contract |
|---|---|
| `-std=spaceyc0` | Accepts only the explicitly implemented v0 language subset. |
| `-std=c23` | Applies C23 semantics to implemented features; unsupported features produce diagnostics. |
| `-pedantic` | Diagnoses extensions and nonconforming constructs within the implemented profile. |

`-std=c23` MUST NOT be advertised as full C23 conformance until the relevant language, library, preprocessing, and implementation-defined requirements are implemented and tested.

The published C23 standard is the normative language reference. This document defines the supported implementation profile, not a replacement for the standard.

## 1.2 Initial target

The initial target is Linux x86-64 using the System V AMD64 ABI and ELF64 object format.

| Property | Initial choice |
|---|---|
| ISA | x86-64 baseline, no required AVX |
| ABI | System V AMD64 |
| Object format | ELF64 |
| Data model | LP64 |
| Endianness | Little-endian |
| Assembler syntax | GNU assembler, Intel syntax |
| Intermediate output | `.s` text, then `.o` through the external assembler |
| Host OS interface | POSIX/Linux |

The ABI implementation MUST follow the maintained x86-64 psABI, including argument classification, caller/callee-saved resources, stack alignment, return values, variadic-call rules when implemented, and object-format requirements.

The first interoperable ABI subset is deliberately narrow:

- Integer and pointer scalar arguments/returns use the INTEGER class.
- `float` and `double` scalar arguments/returns use the SSE class.
- Multiple scalar arguments consume the independent GPR and SSE argument-resource sequences in source order.
- Scalar arguments that do not fit in the relevant resource sequence are passed on the stack using the psABI's required layout and alignment.
- Aggregate parameters and returns by value are unsupported until the complete psABI classification and register-allocation rollback algorithm is implemented. Local `struct`/`union` layout and passing pointers to them are separate features and may be supported earlier.
- `long double`, x87-class values, vectors, variadic calls, and stack-passed over-aligned vector arguments are unsupported until their exact ABI rules are implemented.

Do not infer aggregate calling convention from the scalar register table. A declaration or call that crosses the current ABI boundary must produce a diagnostic, not an approximate call sequence.

The backend MUST preserve the ABI-defined callee-saved resources when it uses them and MUST restore the stack pointer according to the ABI before return. The direction flag MUST be clear at function entry and return; the initial backend does not emit instructions that modify it. The initial backend does not modify MXCSR control bits. XMM data resources are caller-saved under this ABI; their liveness is not initially optimized, so instructions that touch XMM state remain conservative barriers.

ABI register names and resource identities are facts in the x86-64 target description. Generic allocator and selector code MUST NOT embed these names or assume the x86-64 resource count.

## 1.3 Initial data model

The first target profile uses LP64. The following values are target properties and MUST be centralized in one target configuration module rather than duplicated as magic constants.

| C type | Size | Alignment |
|---|---:|---:|
| `char` | 1 | 1 |
| `short` | 2 | 2 |
| `int` | 4 | 4 |
| `long` | 8 | 8 |
| `long long` | 8 | 8 |
| `float` | 4 | 4 |
| `double` | 8 | 8 |
| object pointer | 8 | 8 |
| `size_t` | 8 | 8 |
| `ptrdiff_t` | 8 | 8 |

Initial implementation-defined choices:

- `CHAR_BIT` is 8.
- Plain `char` is signed.
- Signed integers use two's-complement representation.
- `float` and `double` use IEEE-754 binary32 and binary64 representations.
- Pointers are 64 bits.
- Maximum ordinary object alignment supported initially is 16 bytes.
- `long double` is unsupported in `spaceyc0` and MUST be diagnosed.

These assumptions must be checked against the actual target and ABI. They are not properties of every C implementation.

## 1.4 Initial language feature profile

The first executable compiler is a deliberately bounded C23 implementation profile called `spaceyc0`. The table describes the implementation sequence; "later" means recognized and diagnosed as unsupported until complete. It does not mean the feature is optional for a future conforming C23 implementation.

| Feature | `spaceyc0` status | Required behavior when unavailable |
|---|---|---|
| Integer and character types | Required | N/A |
| `bool`, `true`, `false` | Required | N/A |
| `void`, pointers, fixed arrays | Required | N/A |
| `float`, `double` | Staged | Diagnose unsupported operation/type forms precisely |
| Functions and prototypes | Required | N/A |
| Function pointers | After scalar calls | Diagnose unsupported declarator/call forms |
| `struct`, `union`, `enum` | Staged | Diagnose unsupported aggregate forms |
| `typedef` and scopes | Required | N/A |
| `const`, `volatile`, `restrict` | Required in semantics | Never discard qualifier effects |
| `static`, `extern`, `register`, `auto` storage class | Required in supported forms | Diagnose unsupported combination |
| `constexpr` | Later | Recognize keyword; diagnose unsupported declaration |
| `auto` type inference | Deferred pending explicit C23 interpretation policy | Diagnose as unsupported; do not treat as an identifier |
| `nullptr` and `nullptr_t` | Later | Recognize keyword; diagnose unsupported use |
| `typeof`, `typeof_unqual` | Later | Recognize keyword; diagnose unsupported use |
| `alignas`, `alignof` | Later | Recognize keyword; diagnose unsupported use |
| `static_assert` | Required in basic form | N/A |
| `_Static_assert` | Compatibility spelling | Accept as C23-compatible deprecated spelling if enabled |
| Attributes `[[...]]` | Later, except selected no-op semantic attributes | Unknown attributes follow an explicit policy; do not silently discard required semantics |
| `_BitInt(N)` | Later | Recognize keyword and diagnose unsupported type |
| Decimal floating types | Later | Recognize and diagnose |
| Complex/imaginary types | Later | Recognize and diagnose |
| `_Atomic` and atomic operations | Later | Diagnose unsupported use; never lower as ordinary non-atomic access |
| Bit-fields | Later | Diagnose unsupported member declaration |
| Variable-length arrays | Later | Diagnose; do not treat as fixed arrays |
| Variadic functions | Later | Diagnose declarations/definitions/calls until ABI support exists |
| Designated initializers | Later | Diagnose unsupported designator |
| Empty initializer `{}` | Later unless implemented with C23 zero-initialization semantics | Diagnose unsupported form |
| Thread-local storage | Later | Recognize keyword; diagnose unsupported storage duration |
| Standard attributes | Later | Preserve/diagnose according to attribute semantics |
| Inline assembly | Unsupported extension | Diagnose unless a separately specified extension is enabled |

C23 reserved keywords include the standard spellings `alignas`, `alignof`, `bool`, `constexpr`, `false`, `nullptr`, `static_assert`, `thread_local`, `true`, `typeof`, and `typeof_unqual`, as well as `_BitInt`, `_Decimal32`, `_Decimal64`, `_Decimal128`, `_Generic`, `_Atomic`, `_Complex`, and the retained underscore spellings. The lexer MUST recognize the complete reserved-keyword set for the selected C23 mode, even when the parser does not yet implement the associated feature.

**`auto` policy:** As of 21 December 2026, C23's wording around inferred types is treated as requiring an implementation decision tied to the current WG14 clarification status. Recheck WG14 Issue 1102 before implementing inferred `auto` declarations. The parser recognizes `auto`; the initial supported profile accepts only explicitly documented storage-class forms. `auto name = initializer` type inference remains unsupported until the project records the chosen interpretation against the current WG14 defect/clarification status. This is an implementation limitation, not a claim that C23 lacks the feature.

### 1.5 Hosted environment and C library boundary

`scstd` is the compiler's private support library. It is not the C standard library and is not supplied automatically to programs compiled by spaceyC.

The initial target is a hosted Linux environment that uses an externally supplied target sysroot and C library for user programs. `reggolloc` initially implements only the specified static ELF link profile; it does not initially implement libc, startup files, dynamic linking, shared objects, or the complete hosted toolchain contract. A hosted executable requiring dynamic libc startup may continue to use an external system linker until those features are implemented. The compiler may use system headers from the selected sysroot, but those headers must not be confused with proof that every declared library function or header feature is supported by the compiler/runtime/linker combination.

The compiler and linker implementations use audited `scstd` and POSIX OS wrappers. They MUST NOT use unreviewed host library functions that allocate internally. The first bootstrap profile may use a small explicit set of system headers for fixed-width types and POSIX declarations; compiler-owned dynamic memory still goes only through `scstd` arenas.

# 2. Source syntax and parsing profile

## 2.1 Lexical rules

The lexer emits tokens into a reusable lookahead ring. Its capacity is derived from the parser's proven maximum lookahead requirement; it MUST NOT build a whole-translation-unit token array.

### Identifiers and keywords

The initial identifier profile is ASCII:

```text
[A-Za-z_][A-Za-z0-9_]*
```

Universal character names and the full C23 Unicode identifier requirements are later work. If unsupported identifier characters occur, diagnose them rather than splitting one identifier into misleading tokens.

The lexer recognizes all C23 keywords and punctuators in the selected mode. Keywords are token kinds, not ordinary identifier strings. This includes C23 spellings and retained compatibility spellings such as `_Bool`, `_Alignas`, `_Alignof`, `_Static_assert`, `_Thread_local`, and `_Noreturn` where accepted by the selected profile.

### Integer constants

Required lexical forms include:

```c
0
123
0123
0xFF
0b101010
123u
123L
123ULL
1'000'000
0xFF'FF
```

The token records radix, suffix, digit spelling or exact parsed magnitude, and source location. Type selection is performed by semantic analysis according to C23 rules. The lexer MUST NOT choose a type using only the host compiler's integer types.

### Floating constants

The lexer recognizes decimal and hexadecimal floating constant forms, including suffixes, even if some forms are initially unsupported by the semantic/backend layer:

```c
1.0
1.25f
1e10
0x1.8p+2
```

Unsupported suffixes or formats must produce a diagnostic. Target rounding and representation are specified in the target profile; host `strtod` behavior MUST NOT be assumed to be the target's exact constant-conversion semantics without a verified conversion layer.

### Operators and punctuators

Recognize the full C punctuator set needed by the selected standard mode, including:

```text
[ ] ( ) { } . -> ++ -- & * + - ~ !
/ % << >> < > <= >= == != ^ | && ||
? : ; ... = *= /= %= += -= <<= >>= &= ^= |=
, # ##
```

Also recognize C digraph spellings (`<:`, `:>`, `<%`, `%>`, `%:`, `%:%:`) and map them to their corresponding punctuator tokens. Tokenization uses maximal munch. Trigraph processing is not part of C23.

### Comments and translation phases

The source front end must preserve the observable behavior of the C translation phases. At minimum, implement in the required order:

1. Source character mapping and newline normalization according to the selected implementation-defined source encoding.
2. Backslash-newline splicing before comment recognition.
3. Comment replacement with whitespace, without treating comment markers inside literals as comments.
4. Preprocessing-token formation and directive processing.
5. Macro expansion and directive execution.
6. Conversion of preprocessing tokens to language tokens, then parsing and semantic translation.

An implementation may fuse passes, but it must preserve these phase-order effects. In particular, a lexer that removes comments before line splicing is incorrect for some inputs.

### Literals

The first profile supports ordinary character and string literals with standard escapes. Adjacent compatible string literals concatenate after macro expansion and before semantic type determination. C23 `u8`, `u`, `U`, and `L` prefixes are recognized; a prefix is accepted only when the corresponding element type and encoding behavior are implemented. Otherwise emit a targeted unsupported-feature diagnostic. Literal bytes needed after source unmapping are copied once into a literal-owned arena or interned literal pool.

## 2.2 Preprocessor profile

The preprocessor is a streaming preprocessing-token transformer. It MUST NOT construct a complete expanded translation unit in memory.

### Initial directive support

The first usable implementation supports:

```c
#include
#define
#undef
#if
#ifdef
#ifndef
#elif
#else
#endif
#error
```

`#pragma once` is a documented implementation extension, not a C23 directive. The implementation must also recognize C23 preprocessing directives and operators that are not yet supported, including `#elifdef`, `#elifndef`, `#warning`, `#embed`, `__has_include`, and `__has_embed`. Unsupported forms produce an explicit diagnostic rather than leaking unexpanded directive text to the parser.

### Macro support order

Required before describing the preprocessor as practically useful:

- Object-like macros.
- Function-like macros.
- Argument collection with balanced-parenthesis handling.
- Parameter substitution.
- Stringizing (`#`).
- Token pasting (`##`) followed by re-tokenization of the pasted preprocessing token.
- Rescanning and the standard macro-replacement suppression rules.
- Conditional inclusion and preprocessing integer-expression evaluation.
- `#line` and the required predefined macros, including `__FILE__`, `__LINE__`, `__STDC__`, `__STDC_VERSION__`, and `__STDC_HOSTED__`, with values consistent with the selected mode and actual implementation claims.
- Include search paths, include guards, and `__has_include` when advertised.

Variadic macros, `__VA_OPT__`, `#embed`, and C23 `#elifdef` / `#elifndef` may be staged, but are not silently accepted before implementation.

### Macro and source ownership

A macro replacement list MUST NOT retain pointers into an unowned source mapping. When a `#define` is accepted, its replacement-list preprocessing tokens are materialized into the macro arena as compact records. Identifier spellings use the identifier interner. Punctuators use token-kind values. Literal spellings and any spelling needed for stringizing/token pasting are copied or interned exactly once into macro-owned storage.

After the replacement list has been materialized, the source mapping that contained the definition may be unmapped when no other live token, diagnostic, or source-location operation references it. Tokens retain `(file_id, byte_offset, length)` for diagnostics only while that source remains mapped or while a separate source-location service can reopen it. Macro expansion uses macro-owned token records and never dereferences a released header mapping.

Expanded tokens are produced lazily into a reusable token stream/ring. The macro expansion stack is arena-backed and grows with active expansion nesting. Do not use host recursion proportional to nested macro expansions. There is no arbitrary fixed nesting limit in the language profile; OS/resource exhaustion is reported as a preprocessing resource failure.

### Preprocessor integer expressions

`#if` expressions use the C preprocessing integer-expression rules, including macro expansion, `defined`, integer constant parsing, and the required treatment of remaining identifiers. They are not evaluated using the compiler's ordinary typed expression evaluator without preprocessing-specific conversions. Evaluate the expression using the C preprocessing integer rules and the target `intmax_t`/`uintmax_t` widths. Implement the arithmetic with explicit-width bit-vector operations and explicit signed comparisons; do not rely on host signed overflow or host integer promotions.

### Include processing

Each included file has an explicit mapping/read lifetime. Include-cycle handling, include guards, `#pragma once`, and implementation include-depth/resource failure are distinct mechanisms. The compiler may impose a configurable operational resource guard to avoid exhaustion, but it must report the actual failure and must not silently omit a file. It may release file contents after all active tokens are consumed and macro definitions have been materialized independently.

## 2.3 Grammar and parsing contract

The normative grammar and constraints are those of ISO/IEC 9899:2024. The EBNF below documents the initial implementation subset and parser organization; it is not a substitute for the standard grammar and does not claim to list every C23 production.

### Translation unit and declarations

```ebnf
translation_unit
    = { external_declaration } ;

external_declaration
    = function_definition
    | declaration
    | static_assert_declaration ;

function_definition
    = declaration_specifiers declarator compound_statement ;

declaration
    = declaration_specifiers [ init_declarator_list ] ";" ;

init_declarator_list
    = init_declarator { "," init_declarator } ;

init_declarator
    = declarator [ "=" initializer ] ;

static_assert_declaration
    = ("static_assert" | "_Static_assert")
      "(" constant_expression [ "," string_literal ] ")" ";" ;
```

C23 permits the static-assert message to be omitted. The parser MUST accept both the one-argument and two-argument forms. The underscore spelling is a retained deprecated compatibility spelling.

### Declaration specifiers

```ebnf
declaration_specifiers
    = { storage_class_specifier
      | type_specifier
      | type_qualifier
      | function_specifier
      | alignment_specifier
      | attribute_specifier } ;

storage_class_specifier
    = "typedef" | "extern" | "static" | "auto"
    | "register" | "thread_local" | "_Thread_local"
    | "constexpr" ;

type_qualifier
    = "const" | "volatile" | "restrict" | "_Atomic" ;

function_specifier
    = "inline" | "_Noreturn" ;

alignment_specifier
    = "alignas" "(" (type_name | constant_expression) ")"
    | "_Alignas" "(" (type_name | constant_expression) ")" ;

type_specifier
    = "void" | "char" | "short" | "int" | "long"
    | "float" | "double" | "signed" | "unsigned"
    | "bool" | "_Bool" | "_BitInt" "(" constant_expression ")"
    | "_Decimal32" | "_Decimal64" | "_Decimal128"
    | "typeof" "(" (expression | type_name) ")"
    | "typeof_unqual" "(" (expression | type_name) ")"
    | struct_or_union_specifier
    | enum_specifier
    | atomic_type_specifier
    | typedef_name ;
```

This production is descriptive, not a complete grammar for specifier combinations. A specifier collector records a compact bitset/list of encountered specifiers, then validates the exact C23 combination and context. It MUST distinguish C23 `auto` type inference from ordinary storage-class use. In `spaceyc0`, inferred-type declarations remain unsupported pending the documented interpretation policy.

### Declarators

```ebnf
declarator
    = [ pointer ] direct_declarator ;

pointer
    = "*" { type_qualifier } [ pointer ] ;

direct_declarator
    = identifier
    | "(" declarator ")"
    | direct_declarator "[" [ assignment_expression ] "]"
    | direct_declarator "(" [ parameter_type_list ] ")" ;

parameter_type_list
    = parameter_list [ "," "..." ] ;

parameter_list
    = parameter_declaration { "," parameter_declaration } ;

parameter_declaration
    = declaration_specifiers [ declarator ] ;
```

The initial profile accepts only prototype-style function declarators. C23 no longer supports old-style identifier-list function definitions. An empty parameter list in C23 has prototype semantics; do not import pre-C23 "unspecified parameters" behavior.

Declarators are not persistent syntax trees. Use a scratch-arena operation stack. Each entry describes one derived-type constructor and its small associated payload. Apply constructors to the base type in the standard's binding order, then rewind scratch storage. Parameter type records that must survive are copied into the translation-unit type arena.

### Statements

```ebnf
statement
    = labeled_statement
    | compound_statement
    | expression_statement
    | selection_statement
    | iteration_statement
    | jump_statement ;

labeled_statement
    = identifier ":" statement
    | "case" constant_expression ":" statement
    | "default" ":" statement ;

compound_statement
    = "{" { block_item } "}" ;

block_item
    = declaration | static_assert_declaration | statement ;

expression_statement
    = [ expression ] ";" ;

selection_statement
    = "if" "(" expression ")" statement [ "else" statement ]
    | "switch" "(" expression ")" statement ;

iteration_statement
    = "while" "(" expression ")" statement
    | "do" statement "while" "(" expression ")" ";"
    | "for" "(" for_init [ expression ] ";" [ expression ] ")" statement ;

for_init
    = declaration | [ expression ] ";" ;

jump_statement
    = "goto" identifier ";"
    | "continue" ";"
    | "break" ";"
    | "return" [ expression ] ";" ;
```

C23 permits labels in positions beyond the older statement-only grammar, including before declarations and at the end of a compound statement. The parser must implement the exact C23 label grammar when that feature is enabled. Until then, unsupported placements must be diagnosed explicitly. Constraints on `case`, `default`, duplicate labels, `goto`, block scopes, and variably modified types are semantic checks, not mere grammar checks.

### Expressions

Use an explicit-stack Pratt or precedence parser. The parser emits concrete instructions on reductions and does not retain expression nodes. Precedence is the ordinary C precedence hierarchy:

| Highest to lowest | Operators |
|---|---|
| Postfix | `[]`, `()`, `.`, `->`, postfix `++`, `--` |
| Unary | prefix `++`, `--`, `&`, `*`, `+`, `-`, `~`, `!`, `sizeof`, `alignof` |
| Cast | `(type-name)` |
| Multiplicative | `*`, `/`, `%` |
| Additive | `+`, `-` |
| Shift | `<<`, `>>` |
| Relational | `<`, `>`, `<=`, `>=` |
| Equality | `==`, `!=` |
| Bitwise AND | `&` |
| Bitwise XOR | `^` |
| Bitwise OR | `|` |
| Logical AND | `&&` |
| Logical OR | `||` |
| Conditional | `?:` |
| Assignment | `=`, `*=`, `/=`, `%=` and other compound assignments |
| Comma | `,` |

The grammar also needs primary expressions, compound literals, generic selections, and `nullptr` when those features are implemented. Their omission from this subset is deliberate and must be reflected in feature tests and diagnostics.

### Parser ambiguity and lookahead

C parsing cannot be treated as a token-only LL(1) grammar. The parser consults the current ordinary-identifier namespace to distinguish typedef names from ordinary identifiers and to distinguish declaration/type-name contexts from expression contexts. It uses a token cursor with bounded mark/rewind only where required. The actual maximum lookahead is documented and tested for each parser entry point. A fixed ring may be used because the grammar implementation proves a bounded lookahead requirement; it must not be justified by an arbitrary assumed token count.

Input-controlled nesting uses explicit growable stacks, not recursive C calls. This applies to parentheses, declarators, nested statements, macro expansions, and nested initializers. Every growth operation checks integer overflow and preserves the old live stack if the new allocation fails.

### Constant expressions and conversions

Integer constant evaluation MUST implement C integer literal type selection, integer promotions, usual arithmetic conversions, signedness, shift constraints, and constant-expression restrictions using explicit target widths. It MUST NOT rely on host signed overflow. C signed overflow is not an optimizer license to perform host-language undefined arithmetic during compilation.

Floating constants and floating constant expressions require target-correct conversion and rounding. Until that conversion layer exists, unsupported floating constant-expression forms must be diagnosed rather than evaluated using an unverified host `strtod`/`long double` shortcut.

## 2.4 Immediate expression emission

An expression parse result is a compact value descriptor, not a syntax node:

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
    uint32_t escape_value_node; /* pointer-value provenance, or SC_ESCAPE_NODE_NONE */
    uint32_t object_node;       /* known lvalue/container identity, or SC_ESCAPE_NODE_NONE */
    uint8_t  kind;
    uint8_t  flags;
    uint16_t reserved;
} SC_Value;
```

The descriptor identifies the current result location and type. During `-O2`/`-O3`, the two node IDs carry only temporary pointer provenance and known-object identity for escape analysis; they are sentinel-valued when inapplicable. It is consumed by the parent operator and then reused. It MUST NOT retain child-expression pointers.

Examples of required lowering behavior:

- Arithmetic reductions invoke the online instruction selector and emit concrete instructions immediately.
- `&&` and `||` emit conditional branches for short-circuit behavior.
- `?:` emits control-flow labels and branch instructions.
- `sizeof` parses the operand/type without emitting its ordinary runtime evaluation; VLA behavior is unsupported until implemented.
- Function calls preserve argument values according to the ABI and selected evaluation order.
- Lvalue expressions produce an address/location descriptor; the load or store is emitted only when the surrounding operation requires it.

Constant expressions are evaluated during parsing/semantic analysis using C integer promotions, conversions, and overflow rules. Constant folding at this stage does not require an optimizer pass or retained expression tree.

# 3. Compiler architecture and ownership

## 3.1 Pipeline

```text
C source
  |
  v
source reader / file mapper
  |
  v
streaming preprocessor
  |
  v
lexer token ring
  |
  v
streaming parser + semantic checks
  |                       \
  |                        -> type table / symbol table / scope state
  v
online target-described instruction selector
  |
  v
concrete target instruction emitter + fixup records
  |
  v
single canonical per-function target-instruction spool
  |
  v
fixup / label / frame finalization
  |
  v
in-place peephole pass
  |
  +--> local DCE
  |
  +--> optional disk-backed CFG DCE
  v
assembly text writer
  |
  v
.s output -> assembler -> .o
  |
  v
reggolloc (when linking is requested)
  |
  v
static ELF executable (supported initial profile)
```

There is no AST or architecture-neutral IR between parsing and the instruction emitter.

The per-function spool holds concrete target instructions, labels, and function markers. It is the sole canonical sequence of generated machine instructions. It is stored in a temporary file rather than a whole-function RAM array. Optimizer passes modify records in place; dead instructions become tombstones. The final writer skips tombstones.

This spool is necessary to support backward local DCE with bounded RAM. It is not a second program representation: it is the actual target instruction stream, serialized to disk.

## 3.2 Subsystem boundaries

| Module | Responsibility | Must not own |
|---|---|---|
| `source` | Source mappings, file IDs, offsets, source fingerprints | Parsed syntax |
| `lexer` | Tokenize source, proven lookahead ring | Whole-file token list |
| `preprocessor` | Macro and include processing, dependency records | Expanded translation unit copy |
| `parser` | Grammar, sequencing, declaration/function commit boundaries | AST nodes |
| `declarator` | Temporary declarator operations | Persistent declarator tree |
| `type` | Type descriptors, type identity and compatibility | Syntax nodes |
| `symbol` | Identifier bindings, scopes and stable symbol IDs | Heap-allocated symbol objects |
| `target` | Target descriptions and generated target metadata | Hardcoded generic allocator assumptions |
| `select` | Online instruction selection | Candidate instruction sequences or selection DAGs |
| `regalloc` | Generic target-described resource allocation | Architectural register-name assumptions or duplicate ownership state |
| `assembly` | Spool records and textual formatting | Duplicated function code |
| `peephole` | Bounded target-instruction rewrites | Whole-function arrays |
| `dce` | Local overwritten-definition DCE and optional disk-backed cross-block DCE | In-RAM CFG graph, SSA, register versions, def-use chains |
| `incremental` | Persistent fingerprints, dependencies, transactions and invalidation | Whole-project RAM database |
| `reggolloc` | ELF input, symbol resolution, layout, relocation and output | Whole-input RAM object/symbol/relocation arrays |
| `scstd` | Allocation, strings, buffers, files, diagnostics and storage primitives | General-purpose heap |

## 3.3 Token representation

Use a compact token record with 64-bit source offsets so large files are not silently truncated:

```c
typedef struct {
    uint64_t offset;
    uint64_t value;
    uint32_t length;
    uint32_t file_id;
    uint16_t kind;
    uint16_t flags;
} SC_Token;
```

The exact layout may be adjusted, but source offsets and lengths must be range-checked before conversion to `size_t` or OS offsets. Identifier spellings use interned IDs in semantic records. Ordinary tokens reference mapped source bytes by `(file_id, offset, length)` only while the mapping is live. Macro replacement tokens and literals that must outlive the source mapping use independently owned compact storage.

The token ring is sized from proven parser lookahead and contains no translation-unit-length state. Tokens are consumed and reused immediately. There is no persistent translation-unit token array. Incremental token batches, when cached, are stored as disk artifacts and reused only after their source and preprocessing identities are verified.

## 3.4 Type representation

Types are semantic metadata and are permitted. They are not syntax nodes.

```c
typedef enum {
    SC_TYPE_VOID,
    SC_TYPE_BOOL,
    SC_TYPE_CHAR,
    SC_TYPE_INTEGER,
    SC_TYPE_FLOAT,
    SC_TYPE_POINTER,
    SC_TYPE_ARRAY,
    SC_TYPE_FUNCTION,
    SC_TYPE_STRUCT,
    SC_TYPE_UNION,
    SC_TYPE_ENUM
} SC_TypeKind;

typedef struct {
    uint32_t base_type;
    uint32_t size;
    uint32_t alignment;
    uint32_t aux_id;
    uint16_t kind;
    uint16_t qualifiers;
} SC_Type;
```

Type-specific details such as function parameter lists and aggregate members live in compact side tables. Side tables are translation-unit lifetime data, not per-expression objects. Compatible types should be canonicalized where practical, but canonicalization MUST NOT change C compatibility rules. Stable type identities and their dependency fingerprints are retained in the incremental database when needed to validate cached functions.

## 3.5 Symbol and scope representation

Use an open-addressed hash table with compact entries and a separate symbol array in the translation-unit arena.

```c
typedef struct {
    uint64_t hash;
    uint32_t name_id;
    uint32_t type_id;
    uint32_t scope_id;
    int32_t  stack_offset;
    uint16_t kind;
    uint16_t flags;
} SC_Symbol;
```

Required namespaces and distinctions:

- Ordinary identifiers, including objects, functions, typedef names, and enumerators.
- Tag names.
- Labels.
- Member names.
- Linkage and storage duration.

Scope exit uses an insertion watermark or undo log to restore shadowed bindings. It MUST NOT individually free every symbol declared in the scope.

Stable symbol records live in the translation-unit arena. Hash buckets live in two alternating bucket arenas: one active and one staging arena. When growth is required, reset the staging arena, allocate the replacement bucket array there, rehash stable symbol records, switch the active bucket pointer only after rehash succeeds, then reset the former active arena for reuse as the next staging arena. This permits only the brief old-plus-new overlap needed for a safe resize; historical bucket arrays do not accumulate. Growth policy is measured and can be tuned; the load factor is a lookup-performance parameter, not a memory budget.

For persistent cross-invocation identities, symbols receive stable IDs derived from compilation-unit identity and declaration identity, or are matched through a stable declaration key with collision verification. In-memory symbol indices are not assumed to remain stable across recompilations unless the persistent identity contract guarantees it.

## 3.6 Parser state and nesting

Parser state is fixed-size wherever the grammar establishes a fixed requirement and dynamically growable where input nesting can increase required state.

- The token ring is sized from the parser's verified lookahead requirement.
- Expression, initializer, and declarator stacks grow in scratch storage as actual nesting requires.
- Block-scope and control-flow stacks grow as actual nesting requires.
- No input-controlled nesting is implemented by unbounded host-language recursion.

There is no arbitrary language nesting ceiling. Growth arithmetic is checked. If the process cannot acquire more required memory, compilation stops with a controlled resource diagnostic at the best available source location. State is never truncated to fit an invented budget.

## 3.7 Deferred work and fixups

Direct emission does not mean every output detail is known at the first parse point. The compiler uses compact deferred records for information that is semantically necessary but becomes known later. These records are not syntax trees and do not preserve source expressions.

Required deferred-work categories:

| Category | Information retained | Resolution point |
|---|---|---|
| Branch labels | Function-local label ID and target record | Function finalization |
| Forward `goto` | Label symbol ID and branch record offset | Function finalization |
| Frame size | Prologue frame-size placeholder | Function finalization |
| Static/tentative objects | Symbol, linkage, size, alignment, initializer status | Translation-unit finalization |
| Relocations | Symbol ID, relocation kind, addend, output location | Assembly/object emission or `reggolloc` |
| Switch cases | Constant value and case-label ID | End of switch statement |
| Duplicate labels/cases | Compact key records | Scope/function validation |

A generic fixup record may be:

```c
typedef struct {
    uint64_t record_offset;
    int64_t addend;
    uint32_t symbol_or_label_id;
    uint16_t kind;
    uint16_t flags;
} SC_Fixup;
```

Use dedicated compact record forms when a generic record wastes space. Fixups live in the shortest arena or temporary metadata file whose lifetime covers resolution. They refer to target instruction records and semantic symbol IDs, never to parser stack objects.

### Labels and forward branches

Assign monotonically increasing function-local label IDs. Branch instructions store label IDs, not final byte offsets. The assembly writer renders stable local names such as `.Lsc_<function>_<label>`. At function finalization, verify that every referenced label is defined exactly once where required. Undefined or duplicate labels are diagnostics.

### Switch lowering

The initial switch lowering uses a deferred linear comparison dispatch rather than an AST or a large in-memory case tree:

1. Evaluate the controlling expression once and store it in a compiler-owned temporary slot.
2. Emit a branch to a dispatch label located after the switch body.
3. Emit the body and concrete case/default labels in source order, preserving fallthrough.
4. At the end of the body, emit a branch to the switch exit label.
5. Emit the dispatch block: reload the saved controlling value, compare against each recorded case constant, branch to its case label, then branch to `default` or the exit label.
6. Emit the exit label.

Case records are stored in a switch-lifetime side table. The first implementation may use an arena-backed set for duplicate detection; a low-memory mode may use a disk-backed sorted/hashed record file. The case table contains only constants and label IDs, not statement syntax. Dense jump tables are a later measured optimization.

### Function and translation-unit finalization

At function end, resolve the frame size, verify branch labels, resolve switch dispatch, run selected optimizer passes, and commit the finalized function artifact and its dependency record. At translation-unit end, resolve tentative definitions, linkage conflicts, and global/static initialization records. An error prevents final output publication; a partial output file is never presented as a successful compilation.

## 3.8 Incremental unit ownership

Each independently reusable compiler unit has an owner, stable identity, input fingerprint, dependency fingerprint, result fingerprint, format version, and validity state. Function-local IDs MUST NOT escape their function lifetime unless converted into stable persistent identities.

A unit commit is atomic with respect to its semantic metadata and generated artifact. If compilation fails before commit, staged records remain uncommitted and are ignored during recovery. The persistent database is disk-backed; in-memory indexes are bounded caches, not the authoritative store.

# 4. `scstd`: compiler standard support library

`scstd` is the compiler's internal support library. It is not the hosted C standard library provided to programs compiled by spaceyC.

`scstd` owns every dynamic allocation performed by the compiler. The compiler implementation MUST NOT call `malloc`, `calloc`, `realloc`, `free`, `alloca`, or use variable-length arrays. Explicitly specified disk-backed stores may own OS file descriptors and mappings, but they must follow the same checked-growth, ownership, and transaction contracts.

Small fixed-size automatic arrays are permitted when their size follows from a target property or a fixed algorithmic window. Input-sized or potentially deep state belongs in a growable arena-backed or disk-backed structure. Track stack usage during testing; do not impose an arbitrary global stack or compiler-memory budget.

## 4.1 Module layout

```text
scstd/
    base.h
    arena.h
    memory.h
    string.h
    buffer.h
    hash.h
    file.h
    diagnostic.h
    journal.h
    fingerprint.h

    arena.c
    memory.c
    string.c
    buffer.c
    hash.c
    file_posix.c
    diagnostic.c
    journal.c
    fingerprint.c
```

## 4.2 `base.h`

```c
#ifndef SCSTD_BASE_H
#define SCSTD_BASE_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef uint64_t SC_U64;
typedef int64_t  SC_I64;
typedef uint32_t SC_U32;
typedef int32_t  SC_I32;
typedef uint16_t SC_U16;
typedef uint8_t  SC_U8;

typedef struct {
    const char *data;
    size_t length;
} SC_String;

typedef struct {
    const void *data;
    size_t length;
} SC_Bytes;

typedef enum {
    SC_OK,
    SC_ERROR,
    SC_OUT_OF_MEMORY,
    SC_OVERFLOW,
    SC_INVALID_ARGUMENT,
    SC_IO_ERROR,
    SC_LIMIT_EXCEEDED,
    SC_CORRUPT_DATA,
    SC_STALE_CACHE
} SC_Status;

#endif
```

Internal strings are slices and need not be null-terminated. Any API that calls a POSIX function requiring a null-terminated path must use a checked scratch buffer and verify the length before appending `\0`.

## 4.3 Arena API

The arena API provides allocation, stack-disciplined checkpoints, reset, reuse, trimming, and destruction. Marks are not arbitrary rewind handles: they are strict LIFO checkpoints tied to one arena instance and one generation.

```c
#ifndef SCSTD_ARENA_H
#define SCSTD_ARENA_H

#include "base.h"

typedef struct SC_ArenaBlock SC_ArenaBlock;

typedef struct {
    SC_ArenaBlock *first;
    SC_ArenaBlock *current;
    SC_ArenaBlock *cache;
    size_t next_block_hint;
    size_t retention_hint;
    size_t used_bytes;
    size_t reserved_bytes;
    size_t peak_used_bytes;
    uint64_t arena_cookie;
    uint64_t next_mark_serial;
    uint64_t active_mark_serial;
    uint32_t generation;
    SC_Status last_status;
} SC_Arena;

typedef struct {
    SC_ArenaBlock *block;
    size_t offset;
    uint64_t arena_cookie;
    uint64_t serial;
    uint64_t parent_serial;
    uint32_t generation;
} SC_ArenaMark;

SC_Status sc_arena_init(
    SC_Arena *arena,
    size_t initial_block_hint,
    size_t retention_hint
);

void *sc_arena_alloc(
    SC_Arena *arena,
    size_t size,
    size_t alignment
);

void *sc_arena_alloc_zero(
    SC_Arena *arena,
    size_t size,
    size_t alignment
);

SC_ArenaMark sc_arena_mark(SC_Arena *arena);
SC_Status sc_arena_rewind(SC_Arena *arena, SC_ArenaMark mark);
SC_Status sc_arena_commit(SC_Arena *arena, SC_ArenaMark mark);
void sc_arena_reset(SC_Arena *arena);
size_t sc_arena_trim(SC_Arena *arena);
void sc_arena_destroy(SC_Arena *arena);

#endif
```

### Checkpoint validity

- `sc_arena_mark` records the arena cookie, generation, current block/offset, a unique serial, and the previous active serial. It may be called only on an initialized arena; serial exhaustion is reported rather than wrapping.
- Only the currently active top mark may be rewound or committed.
- `sc_arena_rewind` restores the captured position, returns later blocks to the arena's reusable pool, and restores `active_mark_serial` to the mark's parent serial.
- `sc_arena_commit` closes the top checkpoint without rewinding and restores the parent serial.
- Reset increments the generation, clears the active mark serial, and invalidates every outstanding mark.
- A mark from another arena, a prior generation, an already committed/rewound mark, or a non-top nesting level is rejected.
- Callers MUST close marks in LIFO order. Copying a mark does not create a second valid checkpoint.

This contract makes a stale pointer or copied checkpoint unable to rewind storage that has since been reused.

### Allocation behavior

- Allocation is a checked bump-pointer operation.
- Alignment must be a nonzero power of two accepted by the target and OS mapping layer.
- Every addition, alignment round-up, header calculation, and page-rounding operation is checked for overflow before pointer arithmetic or mapping.
- A zero-size request returns `NULL` with `SC_OK` and consumes no storage. Callers must not dereference it. This behavior is part of `scstd`, not a claim about `malloc(0)`.
- Nonzero allocation failure returns `NULL` with a status distinguishing overflow from OS/resource failure where possible.
- `sc_arena_alloc_zero` clears exactly the requested payload bytes, not padding or neighboring allocations.
- Existing live allocations never move when a new block is acquired.

### Growth and reuse policy

Block size, initial block size, `retention_hint`, cache retention, and trimming thresholds are adaptive policy parameters, not memory ceilings. `retention_hint` is a preferred amount of reusable capacity, not a promise to retain it and not a limit on live allocations. Query the OS page size once. Reuse an adequate cached block before mapping new memory. A large request may acquire a suitably sized block directly. A growth heuristic may be geometric, based on recent request sizes and observed allocation frequency, but all arithmetic is checked and no arbitrary maximum byte count is imposed.

On allocation pressure, release cold cached blocks and retry once before returning failure. Safe phase boundaries may trim blocks that are unlikely to be reused. The allocator must never trim a block referenced by a live allocation or active checkpoint.

### Block layout

```c
struct SC_ArenaBlock {
    struct SC_ArenaBlock *next;
    size_t capacity;
    size_t used;
    size_t mapping_size;
    uint32_t flags;
    uint32_t reserved;
    unsigned char data[];
};
```

`mapping_size` records the exact OS mapping length, including header and page-rounding. Metadata is embedded in the mapping; block metadata is not separately heap-allocated.

## 4.4 Arena ownership and lifetime rules

| Arena | Lifetime | Contents |
|---|---|---|
| `tu_arena` | One translation unit | Types, symbols, macro descriptors, global declarations |
| `macro_arena` | One translation unit or earlier when safe | Materialized replacement-list tokens and literal spellings required for expansion |
| `scratch_arena` | One parser operation | Temporary expression, declarator, initializer, and constant-evaluation state |
| `function_arena` | One function | Local symbols, frame-slot ownership, local labels and fixups |
| `literal_arena` | One translation unit | String and literal data that must outlive mapped source files |
| `optimizer_scratch` | One optimizer pass | Rule window, block record, target-state liveness workspace and I/O buffer when stack storage is insufficient |
| `selector_scratch` | One expression reduction | Only transient rule-decoding or legalization data; no retained candidate list |
| `incremental_scratch` | One database operation | Page, journal record, fingerprint and index workspace |
| `linker_scratch` | One linker operation | Current ELF record, current symbol/relocation data and reusable I/O buffer |

Rules:

1. An object MUST NOT retain a pointer into an arena whose lifetime ends earlier.
2. A scratch allocation must not escape its enclosing operation unless ownership is explicitly transferred.
3. Function-only state is reset only after final target output and persistent function metadata are safely committed.
4. Macro definitions own all replacement-list data they need; source mappings may be released only after no live token/diagnostic refers to them.
5. Every allocation site identifies its owning arena and lifetime.
6. Resizable arrays and hash tables must reuse or replace old storage rather than accumulating historical capacities.
7. Optional optimizer failure must leave the canonical instruction spool valid. Required compiler allocation failure stops compilation.
8. No arena may be reset while a live object or active mark references its region.
9. Persistent database records never retain raw pointers into transient arenas.

### Statistics definitions

The arena reports distinct quantities:

- **requested live bytes:** payload bytes requested by currently live allocations, if tracked precisely;
- **occupied bytes:** bump-pointer space consumed, including alignment padding;
- **reserved/mapped bytes:** total virtual mappings owned by the arena;
- **peak occupied bytes:** maximum simultaneous occupied bytes;
- **reused bytes:** payload/regions served from previously allocated blocks;
- **trimmed bytes:** mappings returned to the OS.

Do not report one of these as another. Resident-set size is process-wide and should be reported separately by an OS measurement when available, not attributed as exact per-arena RSS.

## 4.4.1 Buffer ownership and reset

A resettable segmented buffer retains the chunk chain and resets each chunk's used cursor. `sc_buffer_reset` MUST NOT set `first = NULL` while leaving the old chunks allocated and unreachable. A buffer can be reset repeatedly without allocating new chunks when its retained capacity is sufficient.

Buffers backed by a shared arena cannot independently return arbitrary middle chunks to the arena. They may reuse their existing chain and release all storage only when the owning arena is reset. If independent trimming is required, give the buffer a dedicated arena or use a dedicated OS-backed spool. Do not claim per-buffer freeing when the arena cannot provide it.

## 4.5 Memory functions

```c
void *sc_memcpy(void *restrict dst, const void *restrict src, size_t size);
void *sc_memmove(void *dst, const void *src, size_t size);
void *sc_memset(void *dst, int value, size_t size);
int sc_memcmp(const void *a, const void *b, size_t size);
```

These functions must implement the documented C-like behavior and be tested for zero length, overlap (`memmove`), and boundary cases. They must not allocate.

## 4.6 String functions

```c
size_t sc_strlen(SC_String s);
bool sc_str_equal(SC_String a, SC_String b);
uint64_t sc_hash_string(SC_String s);
SC_String sc_str_slice(SC_String s, size_t offset, size_t length);
bool sc_str_starts_with(SC_String s, SC_String prefix);
```

All string functions operate on explicit lengths. No function may read beyond `length`. Hashing is deterministic within a compiler build; randomized hash seeds are unnecessary for the initial single-process compiler.

## 4.7 Buffers

```c
typedef struct SC_BufferChunk SC_BufferChunk;

typedef struct {
    SC_BufferChunk *first;
    SC_BufferChunk *current;
    SC_BufferChunk *last;
    size_t length;
    size_t current_offset;
    size_t retained_capacity;
    size_t next_chunk_hint;
    SC_Arena *owner;
} SC_Buffer;

SC_Status sc_buffer_init(SC_Buffer *buffer, SC_Arena *owner, size_t initial_chunk_hint);
SC_Status sc_buffer_append(SC_Buffer *buffer, const void *data, size_t size);
SC_Status sc_buffer_append_byte(SC_Buffer *buffer, uint8_t byte);
void sc_buffer_reset(SC_Buffer *buffer);
```

Each chunk contains `next`, `capacity`, and `used`, with payload in the same allocation. Appending first uses the current chunk; when it fills, the buffer advances to an existing retained next chunk before allocating another. Reset sets all retained chunk cursors to zero and returns `current` to `first`; it preserves the chain. The buffer may trim only when it owns a dedicated arena and can safely reset/rebuild that arena, or when the implementation has a separately specified chunk allocator.

Data proportional to a whole source file, translation unit, or function should be streamed to a file, not accumulated in a buffer. Buffers are for bounded formatting, token fragments, and reusable I/O chunks.

## 4.8 Hash tables

Use open addressing with compact integer indices and stable entry storage. No per-entry allocation or linked-list node allocation.

```c
typedef struct {
    uint64_t hash;
    uint32_t key;
    uint32_t value;
    uint32_t flags;
} SC_MapEntry;
```

Stable symbol records live in `tu_arena`; replaceable buckets live in one of two alternating bucket regions. To grow:

1. Reset the inactive/staging bucket region.
2. Allocate the new bucket table there.
3. Reinsert stable symbol indices by walking the stable symbol array.
4. If any step fails, discard/reset staging and keep the active table unchanged.
5. Only after successful rehash, switch the active pointer and reset the old bucket region for later reuse.

The old and new bucket tables coexist only for the duration of a safe resize. Historical table versions MUST NOT accumulate. Probe arithmetic and capacity growth are overflow-checked. Hash load factor is a performance parameter, not a global memory limit.

Scope rollback uses an undo log or insertion watermark. The log stores only the bucket slots/bindings that changed and their prior values. It must handle deletion/tombstone semantics correctly for open addressing.

Large persistent indexes use disk-backed pages or external sorting rather than growing an unbounded in-memory table. An in-memory hash table is a bounded working cache, not the authoritative project-wide database.

## 4.9 File and OS interface

The internal API may use POSIX/Linux calls but must not use buffered stdio.

Required primitives:

- `open`, `close`
- `read`, `write`, `pread`, `pwrite`
- `lseek`, `ftruncate`
- `mmap`, `munmap`
- `fstat`
- `rename`, `unlink`
- `fsync` where durable output is requested
- `fork`, `execve`, `waitpid` (or an equivalent audited process-launch wrapper) when invoking the external assembler

The implementation may wrap these in `sc_file_*` / `sc_process_*` functions. Partial reads/writes and `EINTR` must be handled. File descriptors have explicit ownership and are closed on every error path.

### Transactional output

Compilation output is never written directly to the user's final path. Create a temporary file in the destination directory so publication can use an atomic same-filesystem rename. Write all assembly, check every write and close result, and rename the temporary output only after parsing, code generation, optimization, and output finalization succeed. On any diagnostic-fatal condition, allocation failure, or I/O failure, close and unlink the temporary output; preserve any pre-existing destination file. For `-c`, assemble to a temporary object path and publish it only after the assembler exits successfully. The instruction spool and analysis files are separate temporary artifacts and are removed on every success and failure path. A crash may leave an unreferenced temporary file, so use a recognizable prefix and clean only files owned by the current compilation; do not delete arbitrary similarly named files.

Incremental compilation and linking stage changed artifacts separately from the last committed generation. Their transaction protocol must preserve the last valid output and database generation until all new artifacts have been validated. If a crash occurs between metadata staging and output publication, recovery must identify and discard or finish the uncommitted transaction according to a specified journal state; it must never mix records from different generations.

In-place optimizer mutation is safe only because the spool itself is temporary and unpublished. An I/O error after a partial mutation aborts that compilation; it must not attempt to continue using a potentially inconsistent spool.

Do not use `fopen`, `fprintf`, `getline`, or other stdio routines in the compiler core: hidden buffering complicates the allocation audit. Use a small custom formatter that emits through a reusable output buffer. The buffer size is an I/O tuning choice, not a compiler-wide memory cap; when a buffer cannot be acquired, use smaller stack chunks or direct writes.

## 4.10 Diagnostics

```c
typedef enum {
    SC_DIAG_NOTE,
    SC_DIAG_WARNING,
    SC_DIAG_ERROR,
    SC_DIAG_FATAL
} SC_DiagnosticKind;

typedef struct {
    uint32_t file_id;
    uint32_t line;
    uint32_t column;
} SC_SourceLocation;

void sc_diag_emit(
    SC_DiagnosticKind kind,
    SC_SourceLocation location,
    SC_String message
);
```

Diagnostics are formatted and streamed immediately; do not accumulate an unbounded diagnostic list. The formatter uses a reusable scratch buffer and falls back to chunked/direct writes if a larger message cannot be buffered. Do not impose a hard-coded diagnostic-count ceiling. A user may explicitly request an error limit, but the default is governed by compiler resources and normal error-recovery policy. Diagnostics must identify the source file and location where available.

Incremental diagnostics are associated with processing-unit identities. When a unit is invalidated, its previous diagnostics become stale and are replaced only when the new unit result commits. A failed rebuild MUST NOT expose old diagnostics as current.

# 5. Direct target instruction emission

## 5.1 Canonical target-instruction stream

A function is emitted as a sequence of concrete target-instruction records. This stream is architecture-specific and is the canonical target program. It is not an architecture-neutral IR. There is exactly one code stream per function; optimizer passes overwrite records in place and mark removed records as tombstones.

The initial record format is fixed-width so direct `pread`/`pwrite` and record-index addressing are simple. It supports up to three explicit operands, which covers the initial scalar x86-64 instruction subset including three-operand `imul`. Implicit architectural operands are described by target opcode metadata. Instructions requiring more explicit operands are unsupported until the spool format is deliberately versioned and expanded. The exact serialized layout is guarded by compile-time assertions.

```c
typedef enum {
    SC_OPERAND_NONE,
    SC_OPERAND_REGISTER,
    SC_OPERAND_IMMEDIATE,
    SC_OPERAND_MEMORY,
    SC_OPERAND_LABEL,
    SC_OPERAND_SYMBOL
} SC_OperandKind;

typedef struct {
    uint8_t kind;
    uint8_t width;
    uint8_t reg;
    uint8_t scale;
    uint8_t base;
    uint8_t index;
    uint8_t segment;
    uint8_t flags;
    union {
        uint64_t immediate;
        struct {
            int64_t displacement;
            uint32_t symbol_id;
            uint32_t relocation_kind;
        } memory;
        uint32_t label_id;
        uint32_t symbol_id;
    } value;
} SC_Operand;

typedef struct {
    uint16_t opcode;
    uint8_t operand_count;
    uint8_t flags;
    uint32_t aux;
    uint32_t label_id;
    uint32_t reserved;
    SC_Operand operands[3];
} SC_Instruction;

/* Natural ABI layout: 8-byte-aligned operands, no packed accesses. */
_Static_assert(offsetof(SC_Operand, value) == 8, "SC_Operand union offset changed");
_Static_assert(sizeof(SC_Operand) == 24, "SC_Operand layout changed");
_Static_assert(offsetof(SC_Instruction, operands) == 16, "SC_Instruction operand offset changed");
_Static_assert(sizeof(SC_Instruction) == 88, "SC_Instruction layout changed");
```

On the initial LP64 x86-64 host ABI, each record is 88 bytes. The record may be extended only by explicitly incrementing the spool-format version and updating all tests. Do not add `packed` attributes to force smaller sizes: unaligned operand access is not an acceptable memory optimization. Do not serialize raw C pointers. Symbol and label operands contain stable integer IDs. A memory operand can express base/index/scale/displacement and a symbol relocation; RIP-relative forms are explicit.

The serialized operand register field is a target-resource identifier, not a generic allocator assumption. Its interpretation is defined by the selected target description and spool target identity.

Permitted structural records:

- `LABEL` — target label marker.
- `FUNCTION_BEGIN` / `FUNCTION_END` — spool delimiters.
- `FRAME_SIZE_PATCH` — target prologue field resolved after local-slot allocation.
- `TOMBSTONE` — removed record, ignored by the writer and optimizer.
- `RELOCATION` — only if represented as a concrete target relocation request with symbol/type/addend.

No structural record may encode architecture-neutral arithmetic or an unresolved source-language expression.

The spool header records format version, target triple/ABI identifier, target-description version, instruction-record size, function identity, record count, and section offsets. Validate the header before every optimization pass. Spool offsets use checked 64-bit file offsets.

## 5.2 Instruction effect metadata

Every opcode and operand form supported by the emitter has one effect description generated from a canonical machine-readable definition. The metadata describes:

- Explicit and implicit register-resource reads/writes.
- Exact subregister or subresource ranges read/written.
- Condition flags read, defined, undefined/clobbered, and preserved.
- Memory read/write behavior and access width.
- Control-flow kind and direct target operand, if any.
- Whether the instruction may trap/fault.
- Whether the instruction has external, volatile, atomic, or other observable effects.
- Whether DCE may delete it when all modeled outputs are dead.
- Whether the instruction is a barrier for an optimizer that does not model a state component.

For the initial x86-64 target, integer DCE tracks the target-described GPR bit resources and arithmetic condition flags used by the supported `Jcc` subset. The number and shape of these resources are obtained from the selected target description and effect schema. The generic DCE implementation MUST NOT assume that every target has sixteen GPRs or x86 arithmetic flags.

XMM state is not initially tracked by liveness. Any instruction that reads/writes XMM state is retained and treated as a conservative barrier that makes all tracked state live before it. This is conservative, not a claim that XMM state does not exist.

An unknown opcode or unsupported operand form is an opaque barrier: keep it, conservatively treat all target-tracked state as used, and do not infer definitions. If a control-flow instruction is unknown, cross-block DCE is disabled for that function.

### Register alias semantics

Effects are specified in target resource ranges, not only register names. For the initial x86-64 target:

- `AL` reads/writes bits 0..7 of `RAX`.
- `AH` reads/writes bits 8..15 of `RAX`.
- `AX` reads/writes bits 0..15 of `RAX`.
- `EAX` reads bits 0..31 and writes bits 0..63 of `RAX`, because a 32-bit GPR write zero-extends to 64 bits.
- `RAX` reads/writes bits 0..63.

The same rule applies to the other GPR families. A write to a 16-bit or 8-bit subregister preserves the other bits. Liveness transfer uses exact target-defined masks. Future targets provide their own alias/resource-range model.

### Flags

The initial x86-64 backend models the arithmetic flags relevant to supported `Jcc` conditions: CF, PF, AF, ZF, SF, and OF. Each instruction metadata entry distinguishes flags it defines from flags it leaves undefined/clobbers and flags it preserves. For liveness, both defined and undefined/clobbered flags kill the previous flag value; only flags explicitly read create uses. Do not treat every arithmetic instruction as writing every flag unless that is the exact conservative behavior for that opcode.

`DF` is tracked separately as an ABI invariant: it must be clear at function entry/exit and before calls. The initial emitter does not generate string instructions or `std`; if future code can modify DF, its effect must be modeled and verified.

## 5.3 Output syntax

The text writer emits GNU assembler Intel syntax:

```asm
.intel_syntax noprefix
.text
```

It supports the required directives as features are implemented:

```asm
.text
.data
.bss
.rodata
.globl
.local
.type
.size
.section
.align
```

The compiler writes a temporary per-function instruction spool. After optimization, it streams the final assembly text from that same spool to the `.s` output and truncates/reuses the spool for the next function. The compiler MUST NOT retain two complete assembly versions in memory or on disk.

## 5.4 Function frames and local-slot reuse

The initial backend uses RBP-relative stack slots and does not use the red zone. The prologue establishes RBP; the epilogue restores RSP/RBP and returns. This is deliberately conservative and makes frame layout, debugging, and fixups easier.

Each object with automatic storage duration has a size, alignment, lexical block owner, and assigned frame offset when it requires memory. The allocator may reuse a slot only when the C object lifetimes are proven non-overlapping. In particular, ordinary non-VLA automatic objects associated with the same block have lifetimes spanning that block; two declarations in the same block MUST NOT be assumed non-overlapping merely because their declarations are textually sequential. Objects in non-overlapping sibling scopes may share storage after the earlier scope ends, subject to control-flow/lifetime validation.

Address-taken objects, objects requiring memory for ABI or volatile semantics, and objects whose representation cannot be held in an available target resource receive slots. Address escape does not extend a C object's lifetime beyond its scope, but any operation that can access the object during its lifetime must see the correct storage. If lifetime analysis is uncertain, allocate distinct slots.

A free-slot record contains offset, size, and alignment. It is returned to a reusable size/alignment-compatible free structure at scope exit. The slot allocator uses one canonical allocation record per live local and does not keep multiple full frame-layout versions. The frame high-water mark determines final frame size.

The frame size is not known at function entry. Emit a fixed-width frame-size patch record in the prologue and resolve it after local-slot allocation is final. Do not retain a duplicate function body to patch the prologue.

Before every call, satisfy the ABI stack alignment for the actual argument layout. The base initial scalar ABI requires 16-byte alignment immediately before `call`; stack-passed vector/over-aligned argument classes are unsupported until their ABI alignment rules are implemented. The emitter must preserve any callee-saved resource it uses. The allocator decides whether to use caller- or callee-saved resources from target/ABI metadata and actual cost; generic code does not hardcode a preferred register list.

C23 labels, `goto`, and scope transitions must be accounted for by the lifetime allocator. Until VLA and complex variably-modified scope entry are implemented, reject unsupported jumps into scopes that would require such lifetime handling.

## 5.5 Target-described online register allocation

### 5.5.1 Design objective

Register allocation MUST be generic and driven entirely by the active target description. The generic allocator MUST NOT contain architectural register names, fixed candidate lists, fixed register priorities, fixed register-count assumptions, hardcoded alias relationships, or architecture-specific ABI rules.

The baseline allocator is online and operates on the existing live `SC_Value` descriptors. It does not build an interference graph, virtual-register chain, whole-function allocation plan, or separate register ownership table.

The design deliberately trades some lookup time for reduced auxiliary memory. A simple implementation may scan the active values and target-described candidates whenever it needs a resource. More elaborate indexes are permitted only when their memory is derived from actual target requirements, is discardable/rebuildable, and does not duplicate authoritative state.

### 5.5.2 Target-defined register resources

The selected target description is the sole authority for:

- Register/resource identities and printable names.
- Register classes and class membership.
- Register views, widths, and aliases.
- Overlapping or mutually exclusive resource ranges.
- Legal instruction operand constraints.
- Implicit instruction resource uses and definitions.
- Caller-clobbered and callee-preserved resources.
- ABI argument and return resources.
- Stack pointer, frame pointer, and reserved-resource constraints.
- Spill size, alignment, load/store legalization, and reload rules.
- Allocation cost weights and target-specific preferences.

The x86-64 description initially defines the resources required by the System V AMD64 ABI. These facts are target data, not generic allocator logic.

The target description is machine-readable and versioned. Its generator produces C tables, Lean definitions where relevant, validation data, and human-readable documentation. A change to register identities, aliasing, instruction constraints, ABI rules, or costs changes the target-description fingerprint and invalidates affected cached artifacts.

### 5.5.3 Register discovery

When an operation requires a target resource, the allocator enumerates legal candidates from the active target description. It does not allocate a candidate array. Candidate enumeration is performed through a generated iterator or sequential table scan.

For each candidate, the allocator checks:

1. The candidate belongs to a legal class for the operation.
2. Its view/width satisfies the operand constraints.
3. It does not conflict with reserved resources or ABI state required at that program point.
4. It does not overlap a resource currently held by a live value that must remain available.
5. It can be legally spilled or preserved if conflict resolution is allowed.

The allocator selects the best legal candidate using the active cost policy and retains only the current best candidate and its cost. It does not retain alternative allocation plans.

### 5.5.4 Resource conflicts and live values

The existing live `SC_Value` descriptors are the baseline authoritative record of temporary-value locations. A separate per-expression or per-function register-ownership table MUST NOT be maintained in the baseline implementation.

To detect occupancy, the allocator scans live values and compares their target resource identities/ranges against the candidate resource. Aliased or overlapping views conflict according to target-description rules. A resource may be reused only after the prior value is no longer live or has been safely spilled.

A value descriptor records its current location kind and the stable target resource ID/view when the value resides in a register. It may also record the spill slot identity when spilled. These fields describe the value's current location; they are not a second ownership database.

### 5.5.5 Demand-driven spilling

Spilling occurs only when no suitable unoccupied candidate exists and a legal spill can make one available.

The allocator:

1. Enumerates currently live values that are legally spillable.
2. Computes each candidate's spill/reload cost using target metadata and current use/lifetime information.
3. Selects the lowest-cost legal victim using a deterministic tie-break rule.
4. Allocates or reuses a spill slot with target-required size and alignment.
5. Emits the required store through the target instruction selector/emitter.
6. Updates the existing `SC_Value` descriptor to identify the spill location.
7. Retries resource selection.

A spilled value is reloaded when a later operation requires it in a target resource. The existing descriptor is updated after reload. Spill slots are reused only when the prior value's lifetime has ended and the slot's size/alignment constraints are satisfied.

There is no fixed spill count, maximum number of live values, predetermined spill threshold, or arbitrary frame-slot ceiling. If required spill storage cannot be acquired, compilation fails with a controlled resource diagnostic; it MUST NOT discard or truncate a live value.

### 5.5.6 Allocation costs

The baseline cost is evaluated without retaining a candidate table. It may consider:

- Whether a candidate is already occupied.
- Whether occupying it forces a spill.
- Spill and reload instruction costs.
- Register-class conversion or move costs.
- Caller/callee preservation costs across calls.
- Operand encoding constraints.
- Target-specific latency/throughput or code-size data when available.

The default cost policy is deterministic and correctness-independent. Cost changes do not change program semantics, but they do change generated code and therefore belong in incremental artifact identity.

### 5.5.7 Memory complexity

Let `R` be the number of legal resource views described by the target and `V` the number of currently live value descriptors. The baseline discovery algorithm uses `O(1)` additional candidate-selection state and `O(R × V)` worst-case scan work per selection request, excluding the already-required live-value descriptors and target metadata.

This is a deliberate time-for-space trade. The implementation MUST NOT add an auxiliary table proportional to `R` or `V` merely to avoid scans unless measurement demonstrates that the performance benefit justifies it and the table can be rebuilt from authoritative descriptors.

The target description itself is input to the compiler and may have size proportional to the target's defined resources and constraints. It is loaded or paged according to the target metadata subsystem; generic algorithms do not duplicate it.

### 5.5.8 Correctness requirements

The allocator MUST preserve:

- Every live expression value and its exact target-width representation.
- Register alias and overlap constraints.
- ABI caller/callee preservation requirements.
- Call-clobber and implicit instruction effects.
- Stack alignment and spill-slot alignment.
- Source-language evaluation and sequencing constraints.
- Correct value state across branches and labels.

Unknown target constraints or unsupported resource classes make the affected operation unsupported. The allocator MUST NOT guess that two register views are independent or that a resource is caller-saved/callee-saved.

## 5.6 Online instruction selection

### 5.6.1 Design objective

Instruction selection is performed online during expression reduction. The initial algorithm is single-pass, syntax-directed, and reduction-time. It selects concrete target instructions as soon as operand types, locations, semantic constraints, and required target effects are known.

The selector MUST NOT construct or retain:

- Expression trees or expression DAGs.
- Instruction-selection trees or DAGs.
- Candidate instruction sequences.
- Alternative code-generation plans.
- Whole-expression cost tables.
- Dynamic-programming selection tables.
- A second target-independent instruction representation.

### 5.6.2 Rule description

Selection rules are declarative target data. A rule describes:

- Source operator or semantic operation.
- Operand type classes and conversion requirements.
- Accepted operand locations and encodings.
- Immediate ranges and relocation constraints.
- Register classes and resource constraints.
- Required scratch resources.
- Spill/legalization requirements.
- Concrete instruction emission recipe.
- Exact effects and control-flow behavior.
- Result type, width, and location behavior.
- Rule identity and version.

A generator produces target rule tables and their Lean/test representations. Generic selector code interprets these rules and emits concrete instructions. The selector does not contain handwritten architectural register names or per-target candidate ordering.

### 5.6.3 Selection procedure

For each expression reduction:

1. Receive the semantic operation, result type, operand descriptors, and current sequencing constraints.
2. Enumerate applicable target rules without materializing a candidate list.
3. Check operand compatibility, legal conversions, instruction encodability, immediate ranges, register constraints, and target effects.
4. Compute the current best legal rule cost while retaining only the best rule identity and cost.
5. Ask the generic resource allocator for required target resources.
6. Perform demand-driven spilling or legalization only when required.
7. Emit concrete target instruction records directly into the canonical spool.
8. Release or update consumed operand descriptors as the operation's value semantics require.
9. Return one compact `SC_Value` describing the result's type and current location.

No candidate instruction sequence is retained. If a rule needs multiple instructions, the rule's emission recipe emits them directly once the rule is selected.

### 5.6.4 Cost ordering

The initial selection policy uses deterministic lexicographic criteria, subject to semantic legality:

1. Preserve C semantics and ABI correctness.
2. Satisfy target instruction and operand constraints.
3. Minimize additional required resource acquisition.
4. Minimize additional spill/reload traffic.
5. Minimize emitted instruction records.
6. Minimize encoded instruction size when encoding size is known.
7. Apply deterministic rule identity as a tie-breaker.

This is a low-memory online selector, not a claim of globally optimal machine code. Alternative cost policies may be added as versioned target/compiler policy inputs.

### 5.6.5 Evaluation order

The selector MUST NOT change source-language evaluation order where doing so could alter observable behavior or violate C sequencing rules. It cannot reorder operands merely to reduce register pressure unless the applicable language rules prove that the reordering is permitted and a separate legality check establishes it.

For noncommutative operations, operand identity and order are preserved. For example, `a - b` cannot be changed into `b - a` to simplify allocation. For function calls, the compiler's supported evaluation-order policy must be documented and conform to C's permitted behavior.

### 5.6.6 Legalization

When an operation has no direct legal instruction form, the selected target description may provide a legalization sequence. Examples include materializing an out-of-range immediate, moving a value to an encodable resource, or breaking an unsupported memory form into supported operations.

Legalization is performed after selecting a rule and emits directly to the canonical spool. It does not create a retained intermediate sequence. A legalization sequence must have explicit scratch-resource, spill, effect, and correctness descriptions.

### 5.6.7 Failure behavior

If no supported legal rule exists, the compiler emits a precise unsupported-operation diagnostic. If a legal rule exists but required resource acquisition fails, compilation terminates with a controlled resource error. The selector MUST NOT emit an approximate sequence or silently use an untracked allocation path.

# 6. Optimizer: adaptive low-memory design

## 6.1 Memory objective, never a byte ceiling

The optimizer should operate in a small working set on ordinary workloads. This is a performance and engineering goal, not a fixed byte ceiling, allocation limit, or correctness condition.

The design reduces memory structurally:

- One canonical target-instruction spool per function.
- No whole-function instruction array in RAM.
- A peephole window derived from the longest active rule.
- One current instruction/effect record at a time.
- Target-described machine-state liveness masks whose dimensions are derived from the active target.
- Optional basic-block analysis records stored on disk, not as a RAM CFG object graph.
- Shared adaptive I/O buffering.
- Arena reuse at pass boundaries.

No pass may retain a full pre-optimization and post-optimization copy of the same instruction stream. Analysis metadata is permitted when it is not a second program representation and when its purpose, lifetime, and storage location are explicit.

RAM complexity of the initial local passes is independent of instruction count. Disk space for the canonical spool and optional block-analysis file grows with the function. Disk usage, I/O, and peak RAM are reported separately.

## 6.2 Adaptive workspace and failure behavior

Optimizer memory has three categories:

1. **Intrinsic target state:** target-described register/resource and flag liveness state, current instruction/effect data.
2. **Rule-dependent state:** the instruction window required by the longest enabled rule.
3. **Performance state:** I/O buffers and optional block-record caches.

Acquire all required workspace before mutating the spool. A pass must not start and then discover that it needs an untracked allocation halfway through a rewrite. Prefer a reusable buffer sized from current workload and available resources, and process sequential record ranges in batches. If the preferred I/O buffer cannot be allocated, retry with a smaller buffer; if that fails, fall back to direct record-sized I/O. Direct I/O may be slow but must remain correct and is a resource-failure path, not the normal I/O strategy.

If an optional pass cannot acquire its intrinsic state or metadata file, skip that pass and preserve the valid canonical spool. If a hard I/O error occurs after in-place mutation begins, abort the compilation, discard the temporary output, and report an error. Do not publish a possibly corrupted spool. A required frontend/backend allocation failure also aborts cleanly.

No fallback may use an untracked heap allocator, truncate analysis state, assume missing resources are dead, or weaken a safety precondition.

## 6.3 Optimization principles

The first optimizer favors local transformations with short proof obligations and low state:

- No SSA construction.
- No register versioning.
- No def-use chains.
- No global value numbering.
- No common-subexpression table.
- No loop unrolling or loop-invariant code motion.
- No arbitrary instruction scheduling.
- No whole-function RAM CFG or instruction array.
- No retained code-version history.

These are excluded because the initial compiler does not need their complexity. They may be reconsidered only with an explicit algorithm, measured benefit, memory model, and Lean proof plan.

## 6.4 Canonical spool and metadata

Each function has one canonical target-instruction spool. Peephole and DCE rewrite instruction records or replace them with tombstones in that same spool. The final assembly writer reads surviving records from the spool.

Cross-block DCE may use a separate temporary **analysis metadata file** containing one compact record per basic block. It stores only block ranges, successor IDs, use/def masks, and live-in masks. It does not store instruction copies or alternate instruction sequences. The metadata file is deleted/reused after the function pass completes.

The optimizer may append or overwrite side metadata, but no operation creates a second full function code stream. Spool records use stable record indices so tombstones and rewrites do not invalidate unrelated offsets.

Rewrites must be equal-length or shorter in instruction-record count. A shorter replacement writes tombstones into unused matched slots. Expanding rewrites are deferred to instruction selection or a future explicitly specified spool-insertion algorithm.

## 6.5 Measurement

`--stats` reports at least:

- Peak optimizer scratch bytes.
- Target-state liveness bytes.
- Peephole window record count and bytes.
- I/O buffer size and fallback mode.
- Analysis metadata bytes on disk.
- Instruction spool bytes read/written and peak size.
- Number of passes, blocks, and liveness iterations.
- Rewrites and instructions removed per pass.
- Pass failures/skips.

Track memory trends over small, medium, and large source inputs. No universal byte threshold rejects a build or compilation.

## 6.6 Incremental optimizer execution

Optimizer artifacts are keyed by the finalized function spool fingerprint, target-description/effect-model fingerprint, optimizer pass version, and optimization profile. If those identities match, a previously completed optimizer result may be reused.

When a function changes, rebuild that function's canonical spool and rerun the passes whose inputs changed. A change to target effect metadata invalidates every result whose proof/effect assumptions depend on that metadata. If block-level invalidation cannot be proven safe, rerun the affected function's complete pass sequence; do not attempt speculative reuse.

Cross-block analysis records include stable block identities within a function generation and explicit predecessor/successor dependencies. A change to a block invalidates its summaries and the liveness fixed point of dependent blocks. The implementation may conservatively recompute the entire function's cross-block dataflow while retaining unaffected earlier compiler artifacts.

# 7. Initial optimization set

## 7.1 Optimization levels

Optimization levels are cumulative profiles. A higher level enables every lower-level pass plus the explicitly listed additions. An unavailable pass is reported as unavailable; it is never silently represented as completed work.

| Level | Enabled work | Intended trade-off |
|---|---|---|
| `-O0` | Direct target emission; no optional post-emission optimizer | Fastest compilation and easiest debugging |
| `-O1` | `-O0` plus bounded peephole rewrites and local overwritten-definition DCE | Cheap local cleanup; low compile-time and memory overhead |
| `-O2` | `-O1` plus disk-backed cross-block target-state DCE and intraprocedural escape classification | Stronger function-local analysis; more I/O and compile time, still no RAM-sized CFG |
| `-O3` | `-O2` plus same-translation-unit interprocedural escape summaries and escape-informed passes that have passed their own legality proofs | Deeper analysis; potentially slower compilation; no inlining or whole-program IR implied |

`-O3` is not a promise that every program runs faster or uses less memory than at `-O2`. It permits more analysis and transformations. It may be slower, and a pass may be skipped when its optional workspace or metadata storage cannot be acquired. A skipped pass must be reported in `--stats` or verbose diagnostics when requested.

`-O2` includes cross-block DCE only after the disk-backed fixed-point implementation passes its proof and differential-test gates. `-O3` interprocedural escape propagation is enabled only after its summary solver passes its own gates. Until then, the corresponding level is rejected as unsupported or explicitly downgraded with a visible diagnostic; it must not silently claim the missing pass ran.

No optimization level changes C semantics. C-required constant evaluation, integer conversions, sequencing, and required compile-time diagnostics happen at every level. These are language implementation, not optional optimizations.

`-Os` and `-Oz` are deferred until a measured code-size cost model exists. They will be separate size-oriented policies, not aliases for `-O2` or `-O3`.

## 7.2 Initial peephole rules

Each rule declares a concrete instruction pattern and exact effects. The working window is derived from the longest active rule. Initial rules use at most three active instruction records. A rule may inspect neighboring records but MUST NOT look through labels, control-flow terminators, calls, unknown instructions, or memory/volatile/atomic barriers unless its proof explicitly includes that boundary.

### P1. Remove a true same-register identity move

Examples permitted when exact operand aliases and widths match:

```asm
mov rax, rax
mov ax, ax
mov al, al
```

Do **not** remove:

```asm
mov eax, eax
```

A 32-bit GPR destination zero-extends the upper half of the 64-bit register, so the instruction changes machine state. The same caution applies to any operand-width or alias mismatch.

The rule requires ordinary MOV semantics with no special prefix, instrumentation, or unusual encoding effect. The replacement is a tombstone.

### P2. Remove a jump to the immediately following label

```asm
jmp .Lnext
.Lnext:
```

Remove only an ordinary direct unconditional branch whose destination label is the next non-tombstone target record in the same function. Do not cross alignment directives, landing-pad metadata, or target-specific markers that can affect layout or semantics. The branch target must be resolved to the exact next label, not merely a nearby symbol.

### P3. No separate peephole DCE rule

Dead register definitions belong to the DCE pass, not a duplicate peephole rule. Keeping one implementation avoids inconsistent purity/effect assumptions.

### P4. Zeroing idiom selection is deferred

Do not initially rewrite `mov eax, 0` to `xor eax, eax`. Although the register result matches, XOR changes flags while MOV preserves them. Add this only after flag liveness and the Lean proof establish that the changed flags are dead on every path before observation. The initial peephole set deliberately avoids this questionable micro-optimization.

## 7.3 Rewrite termination and scan policy

Every enabled initial rewrite must strictly decrease the number of active instruction records or leave the count unchanged while decreasing a documented well-founded local cost measure. The first rule set uses only deletion rewrites, so repeated scans terminate after finitely many changes. A rewrite may not introduce a pattern cycle.

The optimizer scans the spool using a reusable window. Tombstones are skipped for pattern matching, but labels and control-flow boundaries are not skipped. After a full scan makes changes, repeat until a scan makes none, unless the enabled rule set proves a single pass sufficient. This allows a deletion to expose a new adjacent pattern without moving records or copying the stream.

# 8. Dead-code elimination without IR

DCE is implemented over the concrete target-instruction stream. The initial semantics are specified for x86-64, while the data structures and resource dimensions are obtained from the active target/effect description. It is divided into two algorithms so the minimal implementation remains simple and the more useful analysis does not require a RAM-sized CFG.

## 8.1 Machine-state liveness model

The initial x86-64 DCE tracks:

- Sixteen GPR families, each represented by a 64-bit live-bit mask, generated from the active x86-64 target description.
- Arithmetic condition flags CF, PF, AF, ZF, SF, OF.
- No XMM liveness initially. Any XMM instruction is retained and acts as a conservative barrier that makes all tracked GPR bits and arithmetic flags live before it.
- No memory-value liveness initially. Memory instructions are retained, but their address and data resources are represented in the target-defined use/def effects.

A register family mask is required because x86 partial-register writes differ. In particular, a write to `EAX` defines all 64 bits of `RAX` through zero-extension. A write to `AX` or `AL` defines only the corresponding low bits.

`function_exit_live_state` is the union of: (1) the return-value resources required by the declared return type and ABI class; (2) all target-described callee-saved resources used by the function and required to be restored; and (3) the stack-pointer state required for a valid return. The return instruction itself is non-deletable and its effect record describes its stack read/update. This exit state is used by both local DCE and disk-backed cross-block DCE. If a function uses any additional ABI-preserved machine state, that state must be added before instructions affecting it become eligible for deletion.

For a retained instruction:

```text
LiveBefore = Uses union (LiveAfter minus Defs)
```

For an instruction eligible for deletion, delete it only when every bit/resource it defines is dead and it has no observable or potentially trapping effect. When deleted, do not add its input uses to the live set:

```text
if PureDeletable(inst) and (Defs(inst) intersect LiveAfter) is empty:
    replace inst with TOMBSTONE
    LiveBefore = LiveAfter
else:
    LiveBefore = Uses(inst) union (LiveAfter minus Defs(inst))
```

`Defs` includes exact register/resource bits and flags that are defined or clobbered. An instruction that writes both a resource and flags can be removed only when all of those outputs are dead.

## 8.2 Instruction deletion eligibility

An instruction is deletable only when all of these are true:

1. Its semantics are fully represented by the opcode/effect model.
2. It has at least one modeled output.
3. Every defined/clobbered output bit/resource is dead after the instruction.
4. It has no memory read or write.
5. It is not volatile or atomic.
6. It has no control-flow effect.
7. It cannot trap/fault or otherwise produce an observable effect when its result is unused.
8. It is not a call, return, system instruction, or unknown opcode.

Initial candidates are register-only integer MOV, LEA, arithmetic, logical, compare, and test instructions when their exact effects and trap properties permit deletion. Division instructions and any operation with uncertain fault behavior are retained. CMP/TEST can be deleted when all flags they define are dead. A retained memory instruction still contributes address/value resource uses so DCE does not remove their producers.

All loads/stores, including ordinary non-volatile ones, are retained in v0.6. This deliberately postpones dead-load and dead-store elimination. Volatile and atomic operations are always barriers unless a separately verified rule says otherwise.

Calls are always retained. Their metadata records argument-resource uses, caller-clobbered resource definitions, flag clobbers, and stack-pointer effects. If a function contains a `returns_twice` operation such as `setjmp`, cross-block DCE is disabled for that function unless the nonlocal control-flow semantics are explicitly modeled. Unknown calls do not by themselves create arbitrary CFG edges; known `returns_twice` calls are special because they can resume at a saved continuation.

An unknown instruction is retained and treated as using all tracked target state, with no inferred definitions. This is conservative.

## 8.3 Local overwritten-definition DCE (`-O1`)

Local DCE needs no CFG table. It scans each basic block backward using one `SC_LiveState` and one current instruction/effect record.

Basic-block boundaries are created at function entry, labels, and after direct branches/returns. A block ends at a direct conditional branch, direct unconditional branch, return, or function end. Indirect jumps and unsupported control transfers make the containing function ineligible for local block partitioning beyond conservative barrier handling.

At the exit of an ordinary block, seed all tracked target resources and arithmetic flags as live. This is intentionally conservative because the local pass does not know what successor blocks use. At a function return, seed (a) the ABI return resources required by the declared return type, (b) all target-described callee-saved state that must be preserved, and (c) the stack-pointer state required for return. Epilogue/return/memory instructions remain non-deletable. For floating/vector returns, relevant XMM operations are retained under the XMM barrier rule.

Example:

```asm
mov eax, 10
mov eax, 20
jmp .Lexit
```

With all tracked GPR state conservatively live at the block exit, the backward scan retains the last definition of the live EAX value and removes the earlier overwritten definition:

```asm
mov eax, 20
jmp .Lexit
```

This pass reliably removes overwritten definitions and can remove pure register computations whose outputs are killed before the block boundary. Because ordinary block exits conservatively mark all tracked state live, it generally cannot remove a value that remains in a register at the end of a block merely because no successor actually uses it. That limitation is the reason for the separate cross-block pass; do not market local DCE as full control-flow DCE.

## 8.4 Disk-backed cross-block DCE (`-O2` and `-O3`)

Cross-block DCE can remain RAM-constant without constructing a CFG object graph or storing instruction versions. It uses one canonical instruction spool plus one temporary on-disk block-analysis table.

### Supported CFG subset

The first version supports functions whose control flow consists of:

- Fallthrough edges.
- Direct conditional branches to function-local labels.
- Direct unconditional branches to function-local labels.
- Returns.

`switch` is lowered to direct conditional branches. Indirect jumps, computed goto, inline assembly with control flow, exception-like extensions, and unknown control-flow records disable cross-block DCE for that function. `returns_twice` calls also disable it until modeled.

### On-disk metadata

Each basic-block record contains:

- Start and end instruction-record indices.
- Up to two successor block IDs.
- Successor count and block flags.
- `USE` and `DEF` target-state masks.
- `LIVE_IN` mask.

A live-state mask contains the target-defined GPR/resource masks plus the arithmetic-flags mask. `LIVE_OUT` is computed by reading the `LIVE_IN` masks of successor records. The table is stored in a temporary metadata file or a metadata section after the instruction spool. It is not kept as a RAM array.

A label-to-block index is stored on disk and indexed by monotonically assigned label ID. During CFG construction, the compiler scans labels and writes their containing block IDs to that index. Branch target IDs are resolved through the on-disk index. All offsets and record counts are 64-bit and checked.

RAM during a dataflow step contains only the current block record, at most two successor live-in masks, one current instruction/effect record, and the shared I/O buffer. The amount of RAM does not grow with block count or instruction count. Disk metadata grows with block count.

### Block summaries

For each block, scan instructions forward and compute:

```text
USE[B] = resources/flags read before their first definition in B
DEF[B] = resources/flags defined/clobbered anywhere in B
```

For each instruction with `Use` and `Def`:

```text
USE[B] = USE[B] union (Use minus DEF[B])
DEF[B] = DEF[B] union Def
```

Opaque instructions contribute all tracked state to `USE` and no inferred definitions to `DEF`. This preserves values across unknown behavior.

### Liveness fixed point

Initialize every `LIVE_IN[B]` to empty. Repeatedly scan block records until no `LIVE_IN` changes:

```text
LIVE_OUT[B] = union(LIVE_IN[S] for each successor S)
             union function_exit_live_state when B exits the function

LIVE_IN[B] = USE[B] union (LIVE_OUT[B] minus DEF[B])
```

The iteration is monotone from the empty set: bits are only added. It terminates because the tracked machine-state universe is finite. The implementation does not need an in-RAM worklist; it may scan blocks in reverse order to accelerate convergence. The number of scans and file I/O are measured.

### Instruction deletion sweep

After liveness stabilizes, scan each block backward. Seed its live set with the union of successor `LIVE_IN` masks (or `function_exit_live_state` for a function-exit block), then apply the instruction deletion rule in §8.1. Tombstone dead instructions in the canonical instruction spool.

A block's initial `USE`/`DEF` summary may include uses belonging only to instructions that are subsequently deleted. Therefore, after any deletion, recompute block summaries, reset `LIVE_IN` to empty, solve the fixed point again, and run another deletion sweep. Stop when an entire round removes no instruction. Each changing round removes at least one active instruction, so the algorithm terminates. Its disk I/O/time may be superlinear in pathological cases; this is an explicit trade-off for bounded RAM and no duplicate code stream.

### Fallback

If the metadata file cannot be created or an I/O buffer cannot be acquired, skip cross-block DCE and retain the canonical stream. Local DCE may still run. If a hard I/O error occurs after any in-place mutation, abort compilation and remove the temporary output rather than publishing a possibly damaged spool.

## 8.5 Why there is no dead-store elimination yet

Dead-store elimination requires alias, escape, exact byte-range, object-lifetime, volatile, atomic, and call-clobber reasoning. It is not included in v0.6. Future DSE may be limited to compiler-proven private stack slots, but it must define byte-level memory state, escaped-address invalidation, call effects, and volatile/atomic barriers. It must not use an unbounded RAM shadow-memory map or retain duplicate program streams.

## 8.6 DCE correctness conditions

A DCE deletion is permitted only if the effect summary is sound and the liveness solution is a conservative over-approximation of every state component observable on a path out of the block. If the CFG is incomplete or a transfer is unknown, cross-block DCE is disabled or all relevant state is conservatively live.

DCE must preserve:

- All live target register/resource bits, including partial-register and zero-extension effects.
- All live arithmetic flags.
- Memory and I/O effects.
- Volatile and atomic accesses.
- Calls, returns, and control-flow targets.
- Traps/faults that are not proven unobservable.
- ABI state and return values, including stack-pointer and required callee-preserved state.

No memory operation is deleted in v0.6. This sharply limits the first proof surface while still allowing useful register/flag DCE.

## 8.7 Intraprocedural escape analysis

### 8.7.1 Purpose and limits

Escape analysis determines whether a pointer-derived object may become reachable beyond the function or allocation region in which it originates. It does not itself move objects, remove allocations, or reduce runtime memory. It produces conservative facts that later passes may consume.

For ordinary C automatic objects, the compiler already places storage in an activation record or registers. Proving that their addresses do not escape does not magically reduce their size. The useful results are object privacy, more precise alias barriers, and eligibility for future private-memory optimizations.

For heap allocations, a proven non-escaping allocation may make allocation elision or stack promotion conceivable. However, replacing a generic `malloc` call with stack storage is not automatically valid. The compiler must preserve observable allocation failure, allocator interposition/semantic interposition, alignment, object lifetime, pointer observability, and the effects of `free`, `realloc`, and other allocator APIs. v0.6 MUST NOT perform generic `malloc`-to-stack promotion. The analysis is implemented first; allocation transformations require separate proofs and an explicit opt-in contract.

The first implementation is intraprocedural, flow-insensitive, and conservative. It is deliberately not a general C points-to analysis. It must never claim exact alias information.

### 8.7.2 Abstract result

Every tracked object or pointer-holder receives one of three result states:

| State | Meaning | Permitted use |
|---|---|---|
| `LOCAL_PROVEN` | The analysis found no path by which the tracked object becomes externally reachable, under the supported subset | May enable a transformation whose other preconditions are independently established |
| `MAY_ESCAPE` | A modeled operation can make the object externally reachable | Treat as escaping; do not stack-promote or assume private memory |
| `UNKNOWN` | An operation or language feature was not modeled precisely enough | Treat exactly as escaping for safety-sensitive transformations |

`LOCAL_PROVEN` is a proof claim relative to the supported instruction/language model, not an intuition or a best-effort guess. False positives are acceptable: the analysis may classify a local object as `MAY_ESCAPE` even when it does not actually escape. False negatives are forbidden.

The analysis concerns reachability beyond the current function. It is distinct from C object lifetime. An object whose address does not escape still has exactly the lifetime required by C; escape analysis does not extend, shorten, or redefine it.

### 8.7.3 Compact connection representation

Use a disjoint-set / union-find structure to form conservative connection components. It avoids a pointer graph, adjacency lists, points-to sets, SSA, register versions, and def-use chains.

Initial node kinds:

- Addressable automatic object.
- Recognized allocation-site object.
- Pointer-valued local or parameter storage.
- Pointer-containing aggregate object, represented field-insensitively.
- Unknown-origin sentinel.

A node record may use this natural, unpacked layout:

```c
typedef uint32_t SC_EscapeNodeId;

#define SC_ESCAPE_NODE_NONE UINT32_MAX

typedef struct {
    uint32_t parent;   /* root points to itself */
    uint8_t  rank;
    uint8_t  flags;    /* MAY_ESCAPE, UNKNOWN, PARAMETER, ... */
    uint16_t kind;
} SC_EscapeNode;
```

The expected natural record size is 8 bytes; verify with `_Static_assert(sizeof(SC_EscapeNode) == 8, ...)` on the supported host ABI rather than using a packed structure. A `SC_Value` carries only a temporary `SC_EscapeNodeId` while parsing an expression. Relevant symbol records retain their node IDs: pointer-valued symbols retain a pointer-value node, and addressable objects retain an object node. These IDs are function-local and invalid after that function's escape arena is reset. The symbol record stores IDs, not pointers into the escape-node array.

`find` uses path compression; `union` uses rank or size. When components merge, root flags are combined with bitwise OR. A root marked `MAY_ESCAPE` or `UNKNOWN` can never become `LOCAL_PROVEN` again. This monotonicity makes analysis incremental and keeps the proof surface small.

Memory is proportional to the number of tracked nodes, not the number of pointer-flow edges or instructions. For the 8-byte record above, 256 nodes occupy about 2 KiB, 512 about 4 KiB, and 1,024 about 8 KiB, excluding arena block slack and existing symbol metadata. These are estimates, not limits. The edge/relation operations are applied immediately during semantic parsing and are not retained as a separate edge list.

The structure is per function. It is allocated from `function_arena` or a dedicated function-local escape subarena and reset after the function summary has been recorded. It must not accumulate one complete analysis graph per previously compiled function.

### 8.7.4 Relations and propagation rules

The parser performs escape relations while it already has typed expression values and symbol identities. It does not build a syntax tree or defer source expressions.

1. `p = &object`: union the pointer-value node for `p` with the object node.
2. `p = q`: union the pointer-value nodes for `p` and `q`.
3. Pointer-preserving arithmetic and permitted pointer casts retain the same origin component.
4. A conditional expression unions the possible pointer origins into the destination/value component. This is flow-insensitive and may merge unrelated candidates; that only reduces precision.
5. A pointer stored into a known local aggregate connects the aggregate and pointee components. Aggregate fields are initially field-insensitive: all pointer-bearing fields share the aggregate's conservative component.
6. A pointer loaded from a known local aggregate inherits that aggregate component.
7. Storing a tracked pointer into static, global, thread-local, or otherwise externally reachable storage marks its component `MAY_ESCAPE`.
8. Returning a tracked pointer marks its component `MAY_ESCAPE`.
9. Passing a tracked pointer to an unknown, external, indirect, variadic, or unmodeled call marks it `MAY_ESCAPE`.
10. A precisely recognized, non-interposable `free` intrinsic may have a `NO_CAPTURE` summary because it consumes the pointer and does not retain it; this does not authorize stack promotion, and the allocation lifetime ends at that operation. If the compiler cannot prove the call binds to the trusted intrinsic, it remains `UNKNOWN`. `realloc` remains unknown until its old/new-object and failure semantics are modeled.
11. A direct call to a function with a verified same-translation-unit parameter summary uses that summary; see §8.7.8.
12. Pointer-to-integer conversions, inline assembly, unmodeled `memcpy`/`memmove` of pointer representations, unmodeled union/type-punning cases, `setjmp`-like control transfers, and unsupported language extensions mark affected components `UNKNOWN` or disable the analysis for the function.
13. If a destination object is not proven local, storing a tracked pointer through it marks the pointer component `MAY_ESCAPE`.

An object can be stored into a local pointer variable or local aggregate without immediately escaping. If that holder later becomes externally reachable, component merging propagates the escape state to the contained object. Field-insensitive merging may mark more objects as escaping than necessary; it must not miss a contained pointer.

The analysis does not need path-sensitive branch state. Every syntactic assignment contributes a possible relation. That is safe but may merge origins that never coexist on an execution path.

### 8.7.5 Unknown operations and language boundaries

The following are conservative barriers unless separately modeled:

- Indirect calls and function pointers with unknown targets.
- External functions without a trusted summary.
- Variadic calls.
- Inline assembly and opaque intrinsics.
- Pointer values converted to integers or serialized as bytes.
- Unmodeled unions or pointer-containing aggregate copies.
- Unknown memory writes.
- Nonlocal control flow whose effects on local storage are not modeled.
- Volatile or atomic operations involving pointer storage when their effects are not modeled.

A barrier does not necessarily make every object in the function escape. It marks the specific components whose provenance may flow through the unknown operation. If those components cannot be identified soundly, the function's escape result becomes `UNKNOWN` and escape-dependent transformations are disabled for that function.

### 8.7.6 No-escape function summaries

A function summary records effects on pointer parameters. The initial summary is deliberately small:

```c
typedef enum {
    SC_PARAM_NOESCAPE,
    SC_PARAM_MAY_ESCAPE,
    SC_PARAM_UNKNOWN
} SC_ParamEscape;
```

A summary is valid only for the exact function definition, calling convention, and compilation contract from which it was derived. External declarations and indirect calls default to `SC_PARAM_UNKNOWN`.

The first summary format supports only pointer parameter forms whose effects can be modeled. Pointer-to-pointer parameters, pointer-containing aggregates passed indirectly, variadic parameters, callbacks, and writes through unknown aliases default to `UNKNOWN` until their read/write-through effects are explicitly represented. A `noescape` conclusion must not be inferred merely because the callee does not return the parameter directly.

The compiler may later add finer effects such as `MAY_WRITE_THROUGH`, `MAY_RETURN_ALIAS`, and `MAY_CAPTURE`. Do not add them until each effect has a precise definition and a Lean model.

### 8.7.7 Runtime-memory optimizations enabled by escape facts

Escape facts are capabilities, not transformations. A later optimization must state exactly how it uses them.

Potential consumers, in increasing order of implementation difficulty:

1. **Private-object classification:** establish that no unknown external alias can reach a proven local object.
2. **Narrow dead-store elimination:** consider only exact, non-volatile, non-atomic private stack-object byte ranges with complete read/write and call-effect modeling. The first DSE implementation should be limited to exact fixed-width accesses; unknown overlap is a barrier.
3. **Load forwarding / redundant load elimination:** only where intervening writes and aliases are fully modeled.
4. **Allocation elision / scalar replacement:** remove an allocation only when all object state can be represented without changing observable behavior, failure behavior, or pointer identity.
5. **Stack promotion of an allocation site:** deferred. It requires a separate proof that allocation failure is unobservable or preserved, the allocator cannot be interposed in a way that matters, the object size/alignment is supported, pointer identity and lifetime are preserved, the object does not escape, and all `free`/`realloc`/cleanup paths are modeled.

The initial v0.6 implementation performs only escape classification and reports counts. It does not delete memory operations and does not change allocation placement. This is intentional: a correct analysis is useful infrastructure; an unsafe transformation is a miscompiler.

### 8.7.8 Interprocedural escape summaries for `-O3`

The initial interprocedural scope is one translation unit. There is no link-time optimization and no whole-program assumption.

When compiling a function, retain its compact parameter summary and deferred call constraints. Do not retain its complete union-find structure in RAM after the function completes. Serialize only the data needed to propagate parameter escape facts:

- Function identity and summary version.
- Pointer parameter index and current escape state.
- Direct-call target function identity.
- Callee pointer-parameter index.
- Caller component/parameter relation needed to propagate a callee escape fact.

The summary solver uses a monotone fixed point. Internal defined functions begin with their locally observed effects; direct-call constraints propagate `MAY_ESCAPE`/`UNKNOWN` to caller components and caller parameter summaries until no summary changes. External, indirect, unresolved, and unsupported calls remain `UNKNOWN`. Recursive call cycles are handled by the same monotone iteration. No call graph object graph is required in RAM: constraints and summaries may be scanned from a side file using adaptive sequential I/O.

If summary storage or I/O fails, skip interprocedural escape analysis and leave all affected call effects `UNKNOWN`. This may reduce optimization but cannot change program behavior.

### 8.7.9 Allocation promotion policy

Generic calls to `malloc`, `calloc`, `realloc`, or user-defined allocators MUST NOT be converted to stack allocation in v0.6, even when the result is classified `LOCAL_PROVEN`.

Reasons include:

- Allocation failure can be observable through a null check or later control flow.
- Stack exhaustion is not equivalent to an allocator returning a null pointer.
- Standard library symbols can be interposed or wrapped in some supported environments.
- Allocator state and subsequent allocation behavior may be observable.
- `realloc`, `free`, allocator-specific queries, pointer-to-integer conversions, and pointer comparisons complicate identity and lifetime.
- Variable-sized stack reservation, loops, recursion, nonlocal exits, and frame-size rules need their own lowering and correctness model.

A future stack-promotion feature must start with an explicitly recognized allocator contract or compiler intrinsic and a separate opt-in flag. It must be disabled by default until failure behavior and interposition semantics are resolved. Escape analysis alone is never sufficient authorization to promote.

### 8.7.10 Complexity and degradation

For `V` escape nodes and `R` relation operations, union-find uses `O(V)` memory and near-linear amortized relation-processing time, conventionally expressed as `O((V + R) α(V))`. The exact operation count depends on the source. No relation list is stored.

The pass acquires its workspace before mutating any output. If optional workspace cannot be acquired, the compiler skips escape-dependent optimizations and classifies affected objects as `UNKNOWN`; it does not fail otherwise-valid compilation solely because optional escape analysis was unavailable.

`--stats` reports:

- Escape nodes created.
- Union/find operations.
- Components formed.
- `LOCAL_PROVEN`, `MAY_ESCAPE`, and `UNKNOWN` object counts.
- Functions downgraded due to unsupported operations.
- Interprocedural summary iterations and side-file bytes, when enabled.
- Peak function-local escape workspace.

### 8.7.11 Required implementation invariants

1. Escape state is monotone: `LOCAL_PROVEN` may become `MAY_ESCAPE` or `UNKNOWN`, never the reverse.
2. Union combines every member's escape flags.
3. Unknown operations cannot produce `LOCAL_PROVEN`.
4. External/indirect calls are unknown unless an exact trusted summary exists.
5. Function-local node IDs never survive arena reset.
6. Interprocedural summaries contain no pointer into function-local arena memory.
7. An optimizer pass may consume `LOCAL_PROVEN` only if its own transformation proof lists that fact as a precondition.
8. Failure or omission of the analysis causes conservative behavior, never optimistic assumptions.

# 9. Lean verification plan

Lean verifies the mathematical semantics of the supported target instruction subset, instruction-effect summaries, instruction-selection rules, register-resource constraints, peephole rules, DCE equations, escape-analysis facts, incremental validity rules, and arena checkpoint model. A proof of the Lean model is not by itself a proof that the C implementation faithfully implements that model. v0.6 therefore defines both proof obligations and a generated-table/testing bridge.

## 9.1 Project layout

```text
proof/
    SpaceyC/
        BitRange.lean
        MachineState.lean
        Register.lean
        TargetDescription.lean
        RegisterAllocation.lean
        Instruction.lean
        InstructionEffects.lean
        InstructionSelection.lean
        InstructionSemantics.lean
        Peephole.lean
        LocalDCE.lean
        CFGDCE.lean
        EscapeAnalysis.lean
        Incremental.lean
        Linker.lean
        ArenaModel.lean
        Tests.lean
```

## 9.2 Canonical instruction-effect definition

Maintain one machine-readable instruction definition, for example `targets/x86_64/instructions.def` plus `targets/x86_64/effects.def`. It records opcode, operand form, exact target-resource reads/writes, flags read/defined/undefined/preserved, memory effect, control-flow kind, may-trap property, and DCE eligibility.

A generator produces:

- The C opcode/effect tables used by the target backend and `instruction_effects.c`.
- The Lean opcode/effect definitions used by proofs.
- Target selector-rule tables and their rule identities.
- A human-readable table for review.

CI regenerates all outputs and fails if checked-in generated files differ. Operand-dependent effects (such as a resource selected by an operand) are computed by a small audited decoder shared by all passes and tested against the declarative schema.

## 9.3 Machine-state semantics

Model target resources as finite, explicitly identified bit ranges or abstract resources as appropriate for the selected target. For x86-64 GPRs, model each architectural family as a 64-bit bitvector and flags as explicit Boolean state. Model memory as an abstract map for instructions whose memory semantics are modeled. The initial optimizer only deletes register-only integer instructions; memory instructions are retained. Unknown or unmodeled instructions are opaque.

Each supported instruction has an operational semantics. The x86-64 proof model includes partial-register writes, EAX zero-extension, flag preservation/clobber, and implicit operands.

## 9.4 Effect-summary soundness

Prove or mechanically check that each summary over-approximates all state read and written by its instruction. An omitted resource use or flag definition makes DCE unsound. Conservative extra uses/definitions reduce optimization but preserve correctness.

For opaque instructions, the summary uses all tracked target state and infers no definitions. This is intentionally conservative.

## 9.5 Peephole proof obligations

For every rule, prove:

1. The matcher recognizes exactly the stated operand forms.
2. The preconditions are explicit.
3. The original sequence and replacement have the same modeled observable behavior under those preconditions.
4. Partial registers, flags, memory, prefixes, labels, and control flow are included as applicable.
5. Repeated application terminates under the documented instruction-count/local-cost measure.

In particular, prove that `mov r64,r64` and same-width 8/16-bit self-moves are identities, and prove that `mov r32,r32` is not equivalent to a no-op over the full 64-bit register state.

## 9.6 Local DCE theorem

The local theorem assumes a correct block-exit live set and sound uses/defs. It establishes that deleting a pure instruction whose complete defined state is dead cannot affect the live state or observable effects. The local optimizer's conservative all-live block boundary supplies a safe over-approximation without CFG reasoning. It is intentionally weaker than global dead-value elimination.

## 9.7 Cross-block DCE theorem

Formalize the CFG transfer equations over a finite set of blocks and a finite machine-state bitset. Prove:

- The transfer function is monotone.
- Iteration from the empty set terminates at a least fixed point.
- The resulting live-in/live-out sets over-approximate all register/flag state observable along modeled CFG paths.
- A pure instruction whose complete definitions are outside the computed live-after set may be removed without changing observable behavior.

The on-disk implementation is a storage strategy for this finite mathematical relation. It must not change the equations. The block-table reader/writer is tested against an in-memory reference implementation on small generated CFGs.

## 9.8 Arena model

Model arena blocks by identity, capacity, used offset, mapping size, generation, and cache/active status. Prove abstract properties:

- Allocation ranges fit within blocks.
- Alignment is satisfied.
- Arithmetic overflow is rejected before state mutation.
- Only the active top mark can be rewound/committed.
- Reset invalidates all previous-generation marks.
- Reuse never overlaps live allocations.
- Trim releases only inactive cached blocks.
- Growth failure preserves all existing live allocations and leaves the arena usable or cleanly reports failure.

The Lean model does not prove OS `mmap` behavior. C tests and sanitizers validate the concrete mapping layer against the abstract contract.

## 9.9 Implementation correspondence

Lean does not automatically prove the C parser, compiler, GNU assembler, linker, or ABI integration. Bridge the model and implementation with:

- Generated C and Lean tables from one instruction-effect and target-description source.
- C tests that enumerate every supported opcode/operand form and compare computed effects to generated expected masks.
- A small reference interpreter for the modeled instruction subset.
- Randomized before/after execution tests for every optimizer pass.
- Assembly/disassembly checks for emitted instructions.
- Differential tests against established compilers on defined-behavior C programs.
- ABI interoperability tests in both directions.

A passing Lean theorem plus a failing C correspondence test means the implementation is wrong; it is not excused by the theorem.

## 9.10 Escape-analysis verification

Lean models:

- Escape-node identities and union-find equivalence classes.
- Root-flag propagation under union.
- Monotone transition from `LOCAL_PROVEN` to `MAY_ESCAPE`/`UNKNOWN`.
- Each modeled escape sink and pointer-holder relation.
- The soundness condition: if a concrete execution can expose an object beyond its function, the abstract result cannot be `LOCAL_PROVEN`.
- Interprocedural summary propagation as a monotone fixed point.

Required theorems:

1. `union` preserves equivalence and combines all root flags.
2. `find` returns a representative of the same equivalence class.
3. Escape flags are monotone.
4. Every modeled sink marks every connected candidate object as escaping.
5. Unsupported operations never produce a `LOCAL_PROVEN` conclusion.
6. A function summary reports `NOESCAPE` only when no modeled path stores, returns, or forwards the parameter to an unknown/capturing operation.
7. Interprocedural fixed-point propagation is sound for recursive direct-call cycles under the summary model.

Lean does not prove that the C parser correctly identifies every source-language escape sink. Bridge that gap with generated rule tables where applicable, a small reference escape interpreter, randomized source snippets, and differential checks against deliberately conservative classifications. False positives are expected; any false negative is a correctness bug.

## 9.11 Target-description soundness

Model a target description as a finite set of resource identities, resource views, alias/conflict relations, classes, instruction constraints, ABI roles, preservation properties, and spill requirements.

Prove or mechanically validate:

- Every referenced resource identity exists in the description.
- Resource-view ranges are within the described parent resource.
- Alias/conflict relations are symmetric where the schema requires symmetry.
- Mutually overlapping views cannot be treated as independent resources.
- Instruction constraints refer only to declared resources/classes.
- ABI preservation metadata is internally consistent with the selected ABI profile.
- Every supported instruction operand form has a complete effect description or is explicitly opaque.

Generated target metadata is versioned. The generated C and Lean artifacts must have the same source fingerprint.

## 9.12 Online allocation correctness

Model allocator state using the active `SC_Value` descriptors and target-defined resource occupancy. Prove:

1. A candidate is assigned only when it satisfies the operation's target constraints.
2. No two simultaneously live values occupy conflicting resource ranges unless an explicitly modeled tied-operand or aliasing rule permits it.
3. Spilling preserves the exact value representation and does not invalidate other live descriptors.
4. Reloading restores an equivalent value in a legal resource.
5. Spill-slot reuse occurs only after the prior value's lifetime ends and size/alignment constraints match.
6. Caller/callee preservation and call-clobber rules are respected.
7. Allocation failure cannot cause a live value to be dropped or treated as dead.

The proof must not assume a fixed resource count or hardcoded register names. The initial x86-64 target instantiates the generic model with the x86-64 target description.

## 9.13 Instruction-selection correctness

For every selector rule, prove or mechanically validate:

- The rule's source semantic operation and type preconditions are correct.
- Operand conversions preserve C value semantics.
- Encodings satisfy target constraints.
- Emitted instructions implement the requested operation.
- Effects match the canonical instruction-effect model.
- Any legalization sequence preserves semantics and its declared scratch/resource requirements.
- Evaluation order is not changed unless independently proven legal.
- The rule emits no architecture-neutral intermediate representation or retained candidate sequence.

A differential test harness must compare selected sequences against a reference semantic evaluator for all supported operand classes and boundary values.

## 9.14 Incremental validity and invalidation

Model artifact identity as the combination of content identity, dependency identities, compiler version, target/ABI identity, language and execution modes, optimization policy, debug configuration, and relevant tool versions.

Prove or test that:

- An artifact is reused only when every required identity matches.
- A dependency change invalidates all recorded dependents.
- Missing dependency data forces conservative rebuilding.
- A failed transaction cannot mark staged artifacts as committed.
- Recovery after interruption never mixes generations.
- Incremental and clean builds produce equivalent observable outputs for the supported profile.

## 9.15 Linker verification

The linker model must cover ELF header/section/program-header interpretation, symbol binding, section layout, relocation arithmetic, range checks, and output transaction state.

For each supported relocation, prove arithmetic and signed/unsigned range conditions. Validate the output ELF structure with an independent parser and compare execution behavior against a trusted linker for the supported static-link subset. Incremental linking must be differentially compared with a clean full link.

# 10. CLI and build behavior

## 10.1 Initial command-line interface

| Option | Meaning |
|---|---|
| `-std=spaceyc0` | Initial language subset |
| `-std=c23` | C23 mode for implemented features |
| `-E` | Preprocess only |
| `-S` | Emit assembly |
| `-c` | Emit object file through external assembler |
| `-o FILE` | Output path |
| `-I PATH` | Include search path |
| `-D NAME[=VALUE]` | Define macro |
| `-U NAME` | Undefine macro |
| `-O0` | No post-emission optimization |
| `-O1` | Peephole and local overwritten-definition DCE |
| `-O2` | `-O1` plus disk-backed cross-block DCE and intraprocedural escape analysis |
| `-O3` | `-O2` plus same-translation-unit interprocedural escape summaries |
| `-fhosted` / `-ffreestanding` | Select execution environment |
| `-fsyntax-only` | Parse and diagnose without code generation |
| `-g` / `-g0` | Enable/disable debug information |
| `-fno-builtin` | Disable special treatment of library builtins |
| `-fno-escape-analysis` | Disable optional escape analysis |
| `-fno-cross-block-dce` | Disable optional disk-backed cross-block DCE |
| `-Wall` | Enable warning groups |
| `-Werror` | Warnings are errors |
| `-fPIC` | Position-independent code only after relocation semantics are implemented; otherwise diagnose unsupported |
| `--incremental` | Enable dependency-verified incremental reuse |
| `--no-incremental` | Force a clean rebuild while retaining transactional output behavior |
| `--cache-dir=DIR` | Select persistent compiler cache/database directory |
| `--stats` | Print memory and optimization statistics |
| `--version` | Print version |

Initial object build:

```sh
spaceyc -std=spaceyc0 -O1 -c main.c -o main.o
```

Initial static link for the supported freestanding profile:

```sh
reggolloc --static --no-pie main.o runtime.o -o program
```

For hosted programs that require a system C runtime or dynamic linking, use the documented external toolchain until `reggolloc` implements those features.

## 10.2 Orthogonal compiler modes

Do not overload one option family with unrelated meanings. The compiler mode is the product of independent axes:

| Axis | Options | Meaning |
|---|---|---|
| Language dialect | `-std=spaceyc0`, `-std=c23` | Accepted language syntax and semantics |
| Execution environment | `-fhosted`, `-ffreestanding` | Hosted vs freestanding implementation assumptions and library/startup expectations |
| Optimization | `-O0`, `-O1`, `-O2`, `-O3` | Cumulative optional optimization profile |
| Output stage | `-E`, `-fsyntax-only`, `-S`, `-c` | Preprocess, parse/check, emit assembly, or emit object |
| Target | `--target=x86_64-linux-gnu` initially | ISA, ABI, object format, and target data model |
| Diagnostics | `-Wall`, `-Wextra`, `-Werror`, `-Wpedantic` | Warning selection and promotion |
| Debug information | `-g`, `-gline-tables-only`, `-g0` | Debug metadata; does not alter C semantics |
| Builtins/interposition | `-fno-builtin`, `-fno-semantic-interposition` when supported | Controls assumptions about recognized library calls and symbol preemption |
| Analysis controls | `-fno-escape-analysis`, `-fno-cross-block-dce` | Diagnostic/testing switches to isolate optimizer passes |
| Incrementality | `--incremental`, `--no-incremental`, `--cache-dir` | Controls validated artifact reuse, not language semantics |

`-fhosted` is the default for the initial Linux toolchain. `-ffreestanding` disables assumptions that depend on hosted startup or library behavior and changes the predefined environment macros as required by C. It does not mean that the compiler may ignore language semantics.

`-fno-semantic-interposition` must have a precisely documented target/linkage meaning before it is accepted. It is not a general license to rewrite allocator calls. `-fno-builtin` prevents the compiler from applying special semantics to library names unless the user or implementation contract explicitly restores them.

`-fsyntax-only` performs preprocessing, parsing, constraint checking, and required semantic analysis without generating target instructions or output files. It may still allocate the frontend's ordinary semantic tables and update valid incremental dependency metadata if configured.

Example:

```sh
spaceyc -std=c23 -ffreestanding -O2 -g -c kernel.c -o kernel.o
reggolloc --static --no-pie kernel.o runtime.o -o kernel
```

This selects C23 syntax/semantics, a freestanding environment, the `-O2` pass set, debug information, object output, and static linking. These options are independent; changing `-O2` does not change the language dialect or ABI.

## 10.3 Statistics

`--stats` prints at least:

```text
spaceyC statistics

source bytes:                   ...
tokens consumed:                ...
symbol count:                   ...
type count:                     ...
function count:                 ...

arena bytes used:               ...
arena bytes reserved:           ...
arena peak used:                ...
arena bytes reused:             ...

selector rules examined:        ...
selector rule selected:         ...
resource candidates examined:   ...
spills emitted:                 ...
reloads emitted:                ...
spill slots reused:             ...

optimizer peak scratch:         ... bytes
optimizer target-state bytes:   ... bytes
peephole window:                ... records / ... bytes
optimizer I/O buffer:           ... bytes
optimizer fallback count:       ...
escape nodes:                   ...
escape union/find operations:   ...
objects proven local:           ...
objects may escape:             ...
objects unknown:                ...
escape summary iterations:       ...
peephole rewrites:               ...
DCE instructions removed:        ...
optimizer spool bytes:           ...

incremental cache hits:          ...
incremental cache misses:        ...
units invalidated:               ...
units rebuilt:                   ...
database bytes read/written:     ...
database peak disk usage:        ...
```

Distinguish reserved virtual memory, committed memory, bytes currently used, peak used, and resident memory where measurable. Never label reserved address space as RAM usage.

# 11. Testing and correctness gates

## 11.1 `scstd` tests

Required arena tests:

1. Zero-byte allocation behavior.
2. Alignment at every supported power of two.
3. Allocation exactly to capacity.
4. Allocation beyond capacity.
5. Size arithmetic overflow.
6. Invalid alignment.
7. Mark and rewind.
8. Nested LIFO marks.
9. Rewind to prior block.
10. Reset and generation invalidation.
11. Cache reuse.
12. Cache trimming.
13. Destroy after partial initialization.
14. Allocation failure from the OS.

Run ASan/UBSan builds where available. Sanitizer runtimes may allocate internally; that is acceptable for test instrumentation but not for the production compiler binary.

## 11.2 Frontend tests

- Every token and punctuator.
- Comments and literals.
- Preprocessor include and macro cases.
- Typedef-name ambiguity.
- Declarator binding.
- Nested scopes and shadowing.
- Type conversions and integer promotions.
- Expression precedence and associativity.
- Short-circuit operators.
- Sequencing constraints.
- Function calls and argument passing.
- Arrays, pointers, structs, unions, and enums as implemented.
- Incremental reprocessing of changed source files and headers.
- Negative include-probe dependency invalidation.
- Macro-environment changes invalidating dependent preprocessing artifacts.

## 11.3 Backend and ABI tests

Compile functions with spaceyC and call them from a reference compiler, then reverse the direction. Test:

- Integer and pointer arguments.
- Floating arguments.
- Return values.
- Caller/callee-saved resource preservation.
- Stack alignment.
- Nested calls.
- Recursion.
- Struct layout and alignment when implemented.
- Position-independent references when implemented.
- Resource alias conflicts and subregister behavior.
- Spill/reload correctness under deliberately high register pressure.
- Spill-slot reuse after proven value death.
- Selector legality for immediate, memory, and register operand combinations.
- No selector evaluation-order changes that violate C sequencing rules.

## 11.4 Optimizer tests

For each rewrite:

- Positive pattern test.
- Negative pattern test.
- Flag-live test.
- Partial-register test.
- Label/branch boundary test.
- Unknown-instruction barrier test.
- Volatile/atomic barrier test where supported.
- Lean theorem build.

For DCE, generate short random instruction blocks from the modeled safe subset. Execute original and optimized blocks in a small reference interpreter over randomized initial machine states. Compare all live-out target resources, flags, memory, and observable effects. This is differential validation, not a replacement for the Lean proof.

### Escape-analysis tests

Test at least:

- Local address never stored outside the function: expected `LOCAL_PROVEN`.
- Returning a local or allocation-derived pointer: expected `MAY_ESCAPE` (without relying on execution of invalid post-lifetime access).
- Storing a pointer into a global/static/TLS object: expected `MAY_ESCAPE`.
- Passing a pointer to an unknown external or indirect call: expected `MAY_ESCAPE`/`UNKNOWN`.
- Copying a pointer through multiple local pointer variables: provenance remains connected.
- Conditional assignment from two possible objects: both may be conservatively connected.
- Pointer stored in a local aggregate which later escapes: contained object becomes `MAY_ESCAPE`.
- Pointer stored through an unknown container: affected pointer becomes `MAY_ESCAPE`.
- Pointer-to-integer conversions, inline assembly, unsupported union copies, and unmodeled memory operations: expected `UNKNOWN` or pass disabled.
- Recursive direct-call summary propagation.
- External declaration without summary: `UNKNOWN`.
- Arena reset after a function: no escape node ID remains reachable from retained translation-unit metadata.

Measure node bytes and relation operations separately from instruction spool bytes. Confirm workspace is proportional to tracked nodes, not instruction count or stored edge count.

## 11.5 Differential compiler tests

Compile the same defined-behavior C test programs with spaceyC and at least one established C compiler. Compare program outputs and externally observable behavior. Do not require assembly text to match.

Tests must avoid relying on undefined or implementation-specific behavior unless the test explicitly checks the selected target implementation's documented behavior.

## 11.6 Incremental build tests

For every processing-unit type, test:

- Unchanged inputs produce cache hits when all dependency identities match.
- A source-body change rebuilds the owning function and does not rebuild unrelated functions whose dependencies are unchanged.
- A public type/declaration change invalidates all dependent functions.
- Header changes invalidate translation units that actually depend on the changed header.
- Include-search order changes invalidate include-resolution results.
- Macro-environment changes invalidate affected preprocessing artifacts.
- Target-description, ABI, selector-rule, instruction-effect, compiler-version, or optimization-policy changes invalidate dependent artifacts.
- Missing or corrupt dependency records force conservative rebuilding.
- Failed transactions do not publish partial artifacts or stale diagnostics.
- Interrupted-build recovery never accepts uncommitted records.
- Clean and incremental builds produce semantically equivalent outputs.

## 11.7 Linker tests

For `reggolloc`, test:

- ELF header and table validation, including malformed offsets, sizes, alignments, and counts.
- Input object streaming and spool ownership.
- Local/global symbol handling and duplicate strong-definition diagnostics.
- Undefined-symbol diagnostics.
- Section alignment and placement.
- BSS `p_filesz`/`p_memsz` behavior.
- Every supported relocation at positive and overflow boundaries.
- Rejection of unsupported relocations, object types, symbol forms, and output modes.
- Transactional output preserving an earlier executable on failure.
- Incremental object metadata reuse.
- Symbol-group invalidation and dependent relocation recomputation.
- Incremental link result equivalence to a clean full link.
- Peak RAM measurements on increasing object, symbol, section, and relocation counts.

Use an independent ELF parser and execution tests for generated executables. Do not claim broader compatibility than the tested input/output profile.

# 12. Self-hosting plan

Self-hosting is staged.

| Stage | Compiler used | Result |
|---|---|---|
| Bootstrap 0 | Existing C23 compiler | Builds the first spaceyC executable |
| Bootstrap 1 | Stage 0 spaceyC | Builds a new spaceyC executable from the same source |
| Bootstrap 2 | Stage 1 spaceyC | Builds another executable |
| Comparison | Stage 1 vs Stage 2 | Compare outputs and behavior |

Byte-for-byte identical compiler binaries are desirable but not mandatory until timestamps, paths, symbol ordering, and other nondeterministic inputs are controlled. Functional self-hosting is the initial criterion.

The compiler source must stay within the implemented language subset until the required features land. The self-host build should use a small, audited set of headers. `scstd` should avoid facilities that secretly allocate.

The bootstrap process must also test the incremental database across compiler generations. Cache entries produced by a different compiler binary or incompatible compiler identity are invalid unless the cache format explicitly supports and verifies cross-version reuse. The default policy is to invalidate artifacts on compiler-version changes.

# 13. Repository layout

```text
spaceyc/
|
|-- DESIGN.md
|-- Makefile
|-- README.md
|
|-- scstd/
|   |-- base.h
|   |-- arena.h
|   |-- memory.h
|   |-- string.h
|   |-- buffer.h
|   |-- hash.h
|   |-- file.h
|   |-- diagnostic.h
|   |-- journal.h
|   |-- fingerprint.h
|   |-- arena.c
|   |-- memory.c
|   |-- string.c
|   |-- buffer.c
|   |-- hash.c
|   |-- file_posix.c
|   |-- diagnostic.c
|   |-- journal.c
|   `-- fingerprint.c
|
|-- targets/
|   `-- x86_64/
|       |-- target.def
|       |-- registers.def
|       |-- instructions.def
|       |-- effects.def
|       |-- constraints.def
|       |-- selector_rules.def
|       |-- allocation_costs.def
|       `-- abi_sysv.def
|
|-- src/
|   |-- main.c
|   |-- compiler.h
|   |-- compiler.c
|   |-- source.c
|   |-- lexer.c
|   |-- preprocessor.c
|   |-- parser.c
|   |-- declarator.c
|   |-- expression.c
|   |-- statement.c
|   |-- type.c
|   |-- symbol.c
|   |-- target.c
|   |-- instruction.c
|   |-- instruction_effects.c
|   |-- instruction_select.c
|   |-- regalloc.c
|   |-- assembly.c
|   |-- peephole.c
|   |-- dce.c
|   `-- incremental.c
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
|   |-- relocation.c
|   |-- elf_writer.c
|   |-- incremental_link.c
|   `-- link_stats.c
|
|-- proof/
|   `-- SpaceyC/
|       |-- MachineState.lean
|       |-- Register.lean
|       |-- TargetDescription.lean
|       |-- RegisterAllocation.lean
|       |-- Instruction.lean
|       |-- InstructionEffects.lean
|       |-- InstructionSelection.lean
|       |-- InstructionSemantics.lean
|       |-- Peephole.lean
|       |-- LocalDCE.lean
|       |-- CFGDCE.lean
|       |-- EscapeAnalysis.lean
|       |-- Incremental.lean
|       |-- Linker.lean
|       |-- ArenaModel.lean
|       `-- Tests.lean
|
|-- cache/
|   |-- format.md
|   |-- journal.md
|   `-- dependency_schema.md
|
|-- tests/
|   |-- scstd/
|   |-- lexer/
|   |-- preprocessor/
|   |-- parser/
|   |-- types/
|   |-- backend/
|   |-- abi/
|   |-- selector/
|   |-- regalloc/
|   |-- optimizer/
|   |-- dce/
|   |-- incremental/
|   |-- linker/
|   `-- selfhost/
|
`-- scripts/
    |-- build.sh
    |-- test.sh
    |-- audit_allocations.sh
    |-- verify_generated_targets.sh
    |-- clean_cache.sh
    `-- bootstrap.sh
```

# 14. Implementation order

Do not begin with optimization. Establish the memory and semantic foundations first. Implement persistent identity and transaction primitives early enough that later components do not need invasive retrofits.

| Milestone | Deliverable | Acceptance condition |
|---|---|---|
| M0 | `scstd` arena and OS layer | Arena tests pass; allocation audit clean |
| M1 | Source manager and lexer | Token tests pass; proven lookahead ring |
| M2 | Initial preprocessor | Includes, object/function macros, conditionals |
| M3 | Types and symbol table | Scope/shadowing/typedef tests pass |
| M4 | Declarators and declarations | Pointer/array/function declarators work |
| M5 | Integer expressions and online selection | Correct precedence; selected target instructions emitted during reductions |
| M5.1 | Target description schema and generator | Generated C/Lean metadata agrees; no generic target-name assumptions |
| M5.2 | Generic resource allocator | Live `SC_Value` descriptors are authoritative; no duplicate ownership table |
| M5.3 | Demand-driven spill/reload | High-pressure tests pass; slots are safely reused |
| M6 | Functions and stack frames | Call/return and stack alignment tests pass |
| M7 | Control flow, arrays, pointers | Correct branches, loops, and address calculations |
| M8 | Aggregates | Struct/union layout and initializers |
| M9 | Floating point and ABI | Cross-compiler ABI tests pass |
| M10 | Target instruction spool and fixups | Fixed-width records, label resolution, frame patches, transactional output |
| M10.1 | Stable IDs and content fingerprints | Deterministic identities and collision verification work |
| M10.2 | Persistent journal and transaction recovery | Interrupted transactions are never treated as committed |
| M10.3 | Declaration/function commit boundaries | Completed units can be reused independently |
| M10.4 | Dependency database | Dependency closure and conservative invalidation tests pass |
| M10.5 | Function artifact cache | Unchanged functions are reused only under complete identity match |
| M11 | Peephole optimizer | Each enabled rewrite has Lean proof and regression tests |
| M11.1 | Incremental peephole results | Unchanged function optimizer artifacts can be reused |
| M12 | Local overwritten-definition DCE | Target-state liveness and tombstoning pass randomized tests |
| M12.1 | Basic-block summary identities | Changed blocks invalidate dependent summaries safely |
| M13 | Disk-backed cross-block DCE | Block-table fixed point agrees with Lean/reference CFG model |
| M13.1 | Incremental CFG analysis | Dependency-aware invalidation or safe whole-function fallback works |
| M14 | Intraprocedural escape analysis | Union-find soundness and conservative source/sink classification pass Lean and C correspondence tests |
| M15 | Same-translation-unit escape summaries | Recursive summary fixed point agrees with Lean model; unknown calls stay conservative |
| M15.1 | Incremental escape summaries | Changed callees invalidate dependent caller summaries |
| M16 | Escape-informed memory optimizations | Each DSE/load-forwarding/allocation transform has a separate legality proof; no generic malloc promotion by default |
| M17 | Self-hosting | Bootstrap stages compile and run |
| M18 | C23 expansion | Feature-by-feature conformance work |
| M19 | `reggolloc` ELF reader and input spool | Validated ELF64 relocatable inputs stream to disk-backed spool |
| M20 | External symbol index and resolution | Duplicate/unresolved symbol tests pass without whole-table RAM |
| M21 | Section layout and relocation engine | Supported relocations and overflow tests pass |
| M22 | Static ELF writer | Independent ELF parser validates output; executables run |
| M23 | Incremental object metadata | Unchanged objects avoid redundant ingestion and indexing |
| M24 | Incremental symbol and relocation updates | Changed definitions invalidate dependent relocations |
| M25 | Incremental layout and transactional publication | Incremental link matches clean full-link behavior or safely falls back |

### First implementation task

Start with these files:

```text
scstd/base.h
scstd/arena.h
scstd/arena.c
scstd/file_posix.c
src/main.c
```

Implement and test the arena and OS layer before building the frontend on it. The allocator must have a demonstrated alignment, overflow, growth, rewind, reuse, trimming, and failure contract. Then implement the lexer with proven lookahead and arena-backed stacks for input-dependent nesting. Add stable fingerprint and journal primitives before function caching is introduced.

# 15. Permanent design prohibitions and resource policy

The following are architectural violations unless this specification is deliberately revised:

```text
AST construction                               FORBIDDEN
Architecture-neutral whole-program IR          FORBIDDEN
Per-expression general-purpose heap allocation FORBIDDEN
General-purpose heap allocation in compiler    FORBIDDEN
malloc / calloc / realloc / free in compiler   FORBIDDEN
alloca and VLAs in compiler implementation     FORBIDDEN
Whole-translation-unit token arrays             FORBIDDEN
Whole-function instruction arrays              FORBIDDEN
Whole-function expression-selection trees      FORBIDDEN
Instruction-selection candidate sequence lists FORBIDDEN
Dynamic-programming selection tables            FORBIDDEN
Hardcoded generic register candidate lists      FORBIDDEN
Hardcoded generic register priorities            FORBIDDEN
Duplicate register-ownership state               FORBIDDEN in baseline allocator
Whole-program symbol/relocation arrays in RAM   FORBIDDEN
Unbounded in-memory dependency graph             FORBIDDEN
Unbounded in-memory build cache                  FORBIDDEN
SSA and register-version chains                  FORBIDDEN in the initial optimizer
Def-use chains                                   FORBIDDEN in the initial optimizer
Duplicate pre/post optimizer code streams       FORBIDDEN
Silent acceptance of unsupported C               FORBIDDEN
Optimization without explicit preconditions       FORBIDDEN
Silent fallback to untracked allocation           FORBIDDEN
Truncating analysis state under pressure           FORBIDDEN
Reuse of artifacts with unverified dependencies   FORBIDDEN
Publication of incomplete build/link transactions FORBIDDEN
```

The following are permitted and encouraged:

```text
Compact type descriptors
Compact symbol and scope records
Grammar-sized token lookahead ring
Arena-backed stacks for input-dependent nesting
Target-described register/resource metadata
Online reduction-time instruction selection
Live SC_Value descriptors as authoritative location state
Demand-driven spilling and reload
Concrete target instruction records
One per-function instruction spool on disk
Rule-sized peephole window
Target-derived machine-state liveness masks
Reverse block-local DCE
Arena marks, rewind, reset, growth, trim, and reuse
Compile-time constant evaluation
Adaptive I/O buffering with smaller-buffer/direct-I/O fallback
Disk-backed persistent build and linker databases
External sorting and disk-backed symbol indexes
Dependency-based invalidation and artifact reuse
Transactional cache, object, and executable publication
Optional optimizer-pass skipping when scratch cannot be acquired
Conservative full-unit/full-project rebuild fallback
```

There is **no hard-coded compiler-wide, optimizer-wide, selector-wide, allocator-wide, or linker-wide byte budget**. The initial goal is to keep ordinary optimizer, allocator, and linker working state small, but the implementation must remain correct for larger valid inputs and must not refuse work merely because an arbitrary byte threshold was crossed.

Resource policy:

- Use checked growth and OS-backed mappings for input-dependent structures.
- Prefer segmented or arena-backed growth so large requests do not require copying an entire live structure repeatedly.
- Reuse memory at lifetime boundaries before requesting additional memory.
- Release cold arena blocks at safe phase boundaries and retry after memory pressure.
- Make optional optimization and cache acceleration gracefully degradable; do not degrade language semantics or correctness.
- Report actual memory use, disk use, and growth behavior so the low-memory objective can be evaluated empirically.
- Treat an OS or address-space allocation failure as a resource error, not as permission to corrupt data or silently change compiler behavior.
- When dependency validity is uncertain, rebuild conservatively rather than reuse a potentially stale artifact.

# 16. Final design summary

spaceyC v0.6 is a staged C23-subset compiler written in C23. It directly emits concrete target instructions, has no AST, and has no architecture-neutral IR. Its instruction selector operates online during expression reduction. Its generic register allocator is target-described and uses the existing live `SC_Value` descriptors as its authoritative location state. The optimizer operates on one canonical target-instruction spool. Its incremental build system reuses independently committed artifacts only after dependency verification. `reggolloc` is a separate disk-backed ELF64 static linker sharing `scstd`.

The architecture is memory-conscious and incremental without arbitrary budgets:

- Source tokens stream through a proven-lookahead ring.
- Macro replacement lists own the data they need and do not dangle into unmapped headers.
- Types, symbols, scopes, fixups, parser state, and dependency records have explicit lifetimes.
- Arena checkpoints are arena-specific and strictly LIFO.
- Arena blocks are reused before OS mappings are requested and can be trimmed safely.
- Resettable buffers preserve and reuse their chunks.
- Hash-table bucket storage is replaced and reused rather than accumulating historical copies.
- Stack slots are reused only when C object lifetimes are proven non-overlapping.
- Deferred work is represented by compact fixups, not retained syntax.
- Register resources and instruction constraints come from generated target descriptions.
- Instruction selection is online and emits directly to the canonical target spool.
- The baseline allocator does not retain a second register-ownership table or candidate plan.
- Spills are demand-driven and spill slots are reused after value lifetimes end.
- The optimizer keeps one code stream and uses target-derived compact state.
- Local overwritten-definition DCE uses constant RAM with respect to instruction count; it deliberately uses conservative block exits.
- Optional cross-block DCE stores block summaries on disk and solves liveness with a fixed-size state derived from the target, allowing dead values to be removed across branches without keeping a whole CFG in RAM.
- Escape analysis is a separate proof-producing fact analysis; it does not itself change allocation placement.
- Streaming and change incrementality are both required throughout the compiler pipeline.
- Persistent build records, large dependency indexes, and linker symbol/relocation metadata are disk-backed.
- Unchanged functions and object metadata are reused only when complete dependency identities match.
- Changed dependencies invalidate their recorded dependents; uncertain dependency state causes conservative rebuilding.
- `reggolloc` uses streaming ELF ingestion, external symbol sorting, disk-backed relocation/index data, and transactional output.
- No SSA, register-version chains, def-use chains, whole-program selection tables, duplicate program streams, or whole-program RAM linker tables are required.

Correctness boundaries are explicit:

- Unsupported C23 features are recognized and diagnosed.
- C23 keywords, static assertions, preprocessing phases, and macro-token ownership are specified.
- Target ABI support is limited to implemented argument/return classes; aggregate and vector ABI cases are not claimed before classification exists.
- Instructions with unknown effects are optimizer barriers.
- Memory operations are not deleted until the separate escape-informed DSE implementation passes its own correctness gates.
- DCE uses exact partial-register and flag effects. `mov eax,eax` is not removed as a self-move.
- Generic register allocation contains no hardcoded architectural register assumptions.
- Instruction selection cannot change evaluation order without a separate language-semantics proof.
- Hard I/O errors after in-place mutation abort output publication; final output is published only by same-directory rename after successful compilation/linking.
- Lean proves the model; generated-table consistency and execution tests check the C implementation's correspondence to it.
- Incremental outputs must be equivalent to clean outputs for the supported profile.
- Stale, corrupt, incomplete, or identity-mismatched cache artifacts are never reused.

The objective is not to force every input through an arbitrary KiB limit. It is to make memory usage proportional only to information the compiler genuinely must retain, reuse temporary storage at lifetime boundaries, keep optimizer/selector/linker RAM independent of program size wherever the algorithms permit, and degrade optional optimization rather than correctness when resources are scarce.

## 16.1 Known v0.6 implementation boundaries

The following are intentionally outside the first complete bootstrap profile:

- Full C23 preprocessor completeness, including all `#embed` and variadic-macro cases.
- Unicode identifiers and all source-encoding mappings.
- Full C23 `auto` inferred-type behavior until the WG14 clarification is handled.
- Decimal floating point, `_BitInt`, complex types, and complete floating environment behavior.
- Variably modified types and VLAs.
- Full aggregate and vector ABI classification; the initial target profile supports only the explicitly enumerated scalar INTEGER/SSE ABI subset.
- Atomic operations and the full memory model.
- Dead-store elimination and alias-based memory optimization.
- Indirect control flow and computed goto.
- General interprocedural code motion, inlining, SSA, global value numbering, and loop transforms. The limited same-translation-unit parameter escape-summary solver is separately specified as the `-O3` analysis milestone; it does not imply interprocedural code transformation.
- Generic heap-to-stack promotion, scalar replacement, and escape-dependent memory-op deletion.
- Globally optimal instruction selection; the baseline is online and syntax-directed.
- Graph-coloring register allocation, whole-function interference graphs, and whole-function allocation plans in the initial allocator.
- Dynamic linking, shared objects, PLT/GOT generation, TLS relocations, COMDAT/group semantics, archive extraction, and full GNU `ld` compatibility in the initial `reggolloc` profile.
- Incremental in-place executable layout changes when section growth would invalidate unmodeled addresses; a safe full relink is the fallback.

The initial escape-analysis implementation is intraprocedural, flow-insensitive, and field-insensitive. It may produce false positives, but false negatives are forbidden. It does not perform generic heap-to-stack promotion, scalar replacement, or memory-operation deletion. Same-translation-unit interprocedural summaries are a later `-O3` milestone.

These exclusions are not invitations to accept partial behavior silently. Each feature enters the supported profile only after specification, implementation, and tests are complete.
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

# References

The specification uses the following public references. The ISO standard is normative; drafts, issue trackers, and secondary references are supporting research aids.

1. **ISO/IEC 9899:2024**, *Information technology — Programming languages — C*, Edition 5: <https://www.iso.org/standard/82075.html>.
2. **WG14 C23 working draft N3220**, commonly used as a public text substantially corresponding to C23: <https://www.open-std.org/JTC1/SC22/wg14/www/docs/n3220.pdf>. The purchased ISO publication remains normative.
3. **WG14 issue 1102**, clarification request concerning conditions for C23 `auto` type inference: <https://www.open-std.org/JTC1/SC22/wg14/issues/c23/issue1102.html>. Recheck its status before implementing inferred `auto` declarations.
4. **WG14 project and document index**, for current C standard revisions, defect reports, and proposals: <https://www.open-std.org/JTC1/SC22/wg14/www/projects.html>.
5. **x86-64 System V psABI project**, maintained ABI sources and current specification: <https://gitlab.com/x86-psABIs/x86-64-ABI>.
6. **Linux Foundation AMD64 System V ABI PDF**, useful reference copy: <https://refspecs.linuxfoundation.org/elf/x86_64-SysV-psABI.pdf>.
7. **Lean reference manual**: <https://lean-lang.org/doc/reference/latest/>.
8. **Cornell CS 4120 compiler notes, Escape Analysis**: <https://courses.cs.cornell.edu/cs4120/2022sp/notes/>. Background on using escape results to identify objects whose lifetime is confined to a function and may be stack allocated.
9. **Martin Rinard, Pointer and Escape Analysis research overview**: <https://people.csail.mit.edu/rinard/research/PointerAndEscapeAnalysis/>. Includes discussion of compositional and incremental escape analysis, including analysis policies that focus effort near allocation sites.
10. **Fast Escape Analysis for Region-based Memory Management (2005)**: <https://www.sciencedirect.com/science/article/pii/S1571066105002616>. Background on trade-offs between intraprocedural and interprocedural escape analysis.
11. **System V ABI / ELF gABI references**, including ELF object and relocation definitions: <https://refspecs.linuxfoundation.org/elf/elf.pdf>.
12. **ELF x86-64 relocation definitions**: maintained by the x86-64 psABI project at <https://gitlab.com/x86-psABIs/x86-64-ABI>.

Implementation notes:

- ISO/IEC 9899:2024 is the normative C language reference.
- C23 includes new keywords/spellings and preprocessor features beyond the initial subset; the lexer and preprocessor must distinguish recognition from implementation support.
- The WG14 issue tracker must be rechecked before implementing inferred `auto` declarations.
- The AMD64 psABI classifies aggregates and arguments using ABI classes; scalar register lists alone are not a complete ABI implementation. Stack alignment also depends on the alignment of stack-passed arguments. The backend must follow the maintained psABI rather than infer aggregate behavior from scalar examples.
- ELF relocation calculations and output layout must follow the applicable ELF ABI and x86-64 psABI requirements. The initial `reggolloc` profile is intentionally narrower than a general-purpose ELF linker.

---

**Version:** 0.6  
**Revision focus:** full v0.5 specification retained and integrated with target-described register allocation, online instruction selection, aggressive streaming and change incrementality, and the low-memory `reggolloc` ELF linker.
