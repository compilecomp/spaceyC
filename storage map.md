# spaceyC Storage Map

**Document ID:** SMAP-001
**Version:** 2.2
**Status:** Active
**Applicability:** Wave 4 review-board-closed repository state
**Governing standards:** ACS (`C standard.md`) sections 16, 21, 34, 51 to 67, and 71.2, `design.md` sections 3 and 4, `doc standards.md`

## 1. Purpose

This document is the whole program storage inventory required by ACS sections 52 and 66. It records every backing region the spaceyC compiler allocates or declares, its size class, its owner, its lifetime, and the reasons a region cannot be shared with another logical use. It is updated at every wave boundary; version 2.0 reflects the wave 3 memory checkpoint, which removed the fixed storage regions this inventory had documented as wave 1 or wave 2 bounds and records the ones that remain.

## 2. Scope

The inventory covers the `scstd` and `src` modules of the production binary plus the test registry of the test binary. Test fixture files under `build/` are run artifacts, not compiler storage, and are excluded. Stack frames are reported by `make stack-report`, not restated here; the one path sized window whose placement is itself a checkpoint decision (the `-E` temporary output path) is recorded with the static instances in section 4.

## 3. Definitions

| Term | Meaning |
|---|---|
| Arena role | One named `SC_Arena` instance with one allocation lifetime |
| Static instance | One fixed size singleton object declared at file scope; the codebase driver pattern |
| Mapping | One `mmap` file image owned by the source manager |
| TU lifetime | From `sc_pp_create` (or the first pull) to `sc_pp_destroy` |

## 4. Static instances

The driver modules are static singletons (one live instance per process; the codebase pattern documented in `src/lexer.c` and `src/interner.c`). Their fixed sizes are process constants, not allocations.

| Instance | Declared in | Size class | Notes |
|---|---|---|---|
| Source manager | `src/source.c` | About 250 B | Pointers, counts, and two arena structs; the wave 1 fixed 1.0 MiB `files[256]` × `path[4096]` table was replaced by arena grown records and arena copied paths (wave 3 memory checkpoint, promised here since v1.0) |
| Lexer state | `src/lexer.c` | About 80 B | One active lexer; suspensions live in caller snapshots |
| Interner state | `src/interner.c` | About 120 B | Pointers into its four arenas |
| Macro table state | `src/macro.c` | About 160 B | Pointers into its six arenas |
| Macro expander state | `src/macro.c` | About 250 B | Includes the 64 entry blue paint array |
| Preprocessor state | `src/preprocessor.c` | About 600 B | The fixed `relex_buf[4096]` and `desplice_buf[4096]` windows were eliminated (wave 3 memory checkpoint): relex consumes the paste slice directly and deslicing allocates exact size from the per line scratch |
| Compiler options | `src/compiler.c` | About 3 KiB | Sixty four borrowed `-I` slices and one hundred twenty eight borrowed `-D` and `-U` slices; argv bytes, no copies |
| Test registry | `tests/scstd/registry.c` | About 30 KiB | Fixed capacity tables: 256, 256, 128, 512, 256, 256, and 256 `SC_Test` entries (the wave 4 parser and ctest suites added the sixth and seventh tables; 1920 entries at 16 bytes) |
| Declarator state | `src/declarator.c` | About 100 B | Pointers into its one arena; the op array is arena grown, never a fixed table |
| Parser state | `src/parser.c` | About 272 B | Borrowed singletons plus the scratch arena struct (96 B), two token records, and the frame/counter fields; the frame stack is arena grown per design 3.6 |

Remaining fixed path windows after the checkpoint. The scstd file layer keeps one 4096 byte conversion window per call in `sc_file_open`, `sc_file_open_temp`, and `sc_file_unlink`, because the kernel needs NUL terminated names; `sc_file_rename` keeps two such target property windows simultaneously (kernel path limit; ACS 21.2 and design section 4 fixed algorithmic windows), but it is no longer on the production path: the `-E` publication rename goes through `sc_file_rename_cstr`, which takes no conversion windows, and the `-E` driver's 4096 byte temporary path window now lives only in the finalization helper frame, so the token drain path holds no path sized windows.

## 5. Arena roles

Every arena below is initialized with zero hints and grows through checked doubling. Blocks are reused before new mappings are requested (`scstd/arena.c` policy). The spellings ledgers record block origins so byte offsets stay resolvable across block boundaries.

| Arena | Owner | Lifetime | Contents |
|---|---|---|---|
| `records_arena` | Source manager | Manager lifetime (one compilation in the production drivers) | Stable append only `SC_SourceFile` array grown by doubling; dead arrays from doubling remain until destroy |
| `path_arena` | Source manager | Manager lifetime (one compilation in the production drivers) | One copy of each registered path, compared byte exact for identity dedup |
| `active_bucket_arena`, `staging_bucket_arena` | Interner | TU | Two alternating hash bucket arrays; growth swaps the roles |
| `entry_arena` | Interner | TU | Stable append only entry records; dead arrays from doubling remain until destroy |
| `spelling_arena` | Interner | TU | One copy of each interned spelling |
| `map_buckets_a`, `map_buckets_b`, `map_entries` | Macro table | TU | The `SC_Map` role arenas (design section 4.8) |
| `records_arena` | Macro table | TU | Macro records, bodies, parameter arrays; a failed `#define` rewinds to its mark |
| `spellings_arena` | Macro table | TU | One copy of each non identifier spelling stored by a definition, stringize, or paste |
| `spell_meta_arena` | Macro table | TU | Block origin ledger for `spellings_arena` |
| `scratch` | Macro expander | One expansion chain | Work stack frames, invocations, raw arguments, capture buffers; rewound when the stack drains and on every diagnosed error |
| `spelling_arena` | Macro expander | One expansion chain | Argument pass through literal spellings; reset together with `scratch` |
| `meta_arena` | Macro expander | One expansion chain | Block origin ledger for the expander spelling arena; reset together with `scratch` |
| `arena` | Preprocessor | TU | Include path copies, CLI define queues, include records, conditional stack, `#line` records, pragma once paths |
| `scratch` | Preprocessor | One directive line | `#if` and `#line` token buffers, CLI define token arrays; rewound after every directive line |
| `arena` | Declarator stack | TU | Op array grown by doubling (initial 16 ops), per apply depths and level buckets rewound to the mark at every apply |
| `scratch` | Parser | TU (rewound per declaration) | Frame stack, paren group arrays, parameter type id arrays, composed diagnostic strings; the TU frame mark rewinds after every completed declaration, so peak use tracks the deepest single declarator, not the unit. The arena counters (used/reserved/peak) remain unexposed in the --stats output: a wave 3 scope decision recorded here, not in plan.md |

## 6. Mappings

| Region | Owner | Lifetime | Held reason |
|---|---|---|---|
| Main file mapping | Source manager (caller mapped) | Until after `sc_pp_destroy` | Token spelling and location services |
| Include mappings | Source manager | TU | Same services; the design permits early unmapping, but `sc_pp_spelling` and `sc_pp_locate` may reference any previously seen file at any later point of the TU, so the wave 2 implementation holds every mapping until destroy. This is a documented storage decision, revisited with the incremental database wave |

## 7. Input proportional state

| Structure | Grows with | Bound |
|---|---|---|
| Conditional stack | Nesting depth of `#if` families | Arena growth, no ceiling |
| Include stack | Include depth | Operational guard 200 with a loud diagnostic |
| Source manager file table | Distinct registered paths | Arena growth, no ceiling; distinct paths share one record |
| Interner, macro table arenas | Distinct spellings and macros | Address space; checked arithmetic |
| Directive line buffers | One logical line | Arena growth per line, rewound after the line |

No structure in the compiler retains a whole translation unit of tokens or a whole function of instructions (design section 15 prohibitions). The expanded token stream is produced one token at a time.

## 8. Overlay and reuse decisions

| Region | Reuse decision | Reason |
|---|---|---|
| Preprocessor scratch | Reused for every directive line | Phase lifetimes never overlap |
| Expander scratch and its spelling and meta arenas | Rewound as one unit | Argument and invocation lifetimes end together |
| Interner bucket arenas | Alternating active and staging roles | The `scstd` hash growth discipline; historical bucket arrays never accumulate |
| Paste join slice | Consumed directly by the relex callback, no window | The wave 3 memory checkpoint removed `relex_buf`; the engine keeps the joined bytes alive for the duration of the callback (macro.h `SC_RelexFn` contract) |
| Desplice scratch | Exact size allocation per `sc_pp_spelling` call from the per line scratch | The wave 3 memory checkpoint removed `desplice_buf`; a despliced view is valid only until the next `sc_pp_spelling` call or the next `sc_pp_next` call, whichever comes first (the scratch resets as directive lines end; review board W3C3-R3 F1) |
| Lexer singleton | Suspended by snapshot during includes and relex | One file lexed at a time; snapshots are values, not second instances |

## 9. Unreused storage report

ACS section 66.4 requires every region that cannot be overlaid to state the exact reason.

| Region | Reason it stays distinct |
|---|---|
| Interner spelling and entry arenas | Live for the whole TU; every later phase reads interned spellings |
| Macro table record and spelling arenas | TU lifetime by contract; definitions outlive every invocation |
| Expander scratch during an active chain | Invocation arguments are live while their substitution is rescanned; the table arenas are TU lifetime and cannot serve |
| All included mappings at once | Diagnostic and spelling services may address any earlier file; releasing a mapping early would invalidate token references held by the future parser ring |
| `records_arena`, `path_arena` (source manager) | Address stability of the records across the TU: file ids index the record array, and every registration compares its path byte exact against all earlier path copies, so earlier records and paths cannot be released or overlaid while the manager lives; dead arrays from doubling remain until destroy |

## 10. Concurrency and reentrancy

The compiler is single threaded and not reentrant. No region has concurrent owners. The macro engine argument collection mirror in `src/preprocessor.c` serializes the one reentrancy hazard (directives inside macro arguments) by diagnosis.

## 11. Verification

| Method | Command |
|---|---|
| Allocation audit (no heap, no stdio in the compiler) | `make audit` |
| Peak and occupancy report for the preprocessor arenas | `spaceyc -fsyntax-only --stats FILE` |
| Stack frames | `make stack-report` |
| Sanitizers | `make check` |
| Arena block boundary regression | `tests/preprocessor/macro_test.c` paste and spelling suites |

The interner, macro table, and expander arena totals are not yet reported by `--stats`; scstd arenas do not track reused bytes (design section 4.4 lists the quantities; the counters are a wave 3 item recorded in `plan.md`). The stack report gate now reviews the reduced frames: the `-E` drain frame no longer carries the temporary path window, which lives only in the finalization helper frame.

## 12. Revision history

| Version | Description |
|---|---|
| 1.0 | Wave 2 publication: full inventory of static instances, arena roles, mappings, and reuse decisions. |
| 2.0 | Wave 3 memory checkpoint: the source manager's fixed 1.1 MiB `files[256]` × `path[4096]` table was replaced by two arena roles; the preprocessor's `relex_buf[4096]` and `desplice_buf[4096]` windows were eliminated; the remaining fixed path windows (`sc_file_rename`, the `-E` finalization helper frame) are recorded; the file table input proportional bound and the unreused storage reasons were updated. |
| 2.1 | Wave 4 checkpoint 1: the declarator stack and parser singletons and their two arena roles were added (reviewer 5 found the entry missing from the history at publication; recorded here retroactively). |
| 2.2 | Wave 4 review board close: the test registry's seventh table (30 KiB total), the parser state's true 272 B size class, the declarator stack's initial 16-op capacity, and the counter-exposure scope note. |
