# spaceyC Storage Map

**Document ID:** SMAP-001
**Version:** 1.0
**Status:** Active
**Applicability:** Wave 2 repository state
**Governing standards:** ACS (`C standard.md`) sections 51 to 67 and 71.2, `design.md` sections 3 and 4, `doc standards.md`

## 1. Purpose

This document is the whole program storage inventory required by ACS sections 52 and 66. It records every backing region the wave 2 compiler allocates or declares, its size class, its owner, its lifetime, and the reasons a region cannot be shared with another logical use. It is updated at every wave boundary.

## 2. Scope

The inventory covers the `scstd` and `src` modules of the production binary plus the test registry of the test binary. Test fixture files under `build/` are run artifacts, not compiler storage, and are excluded. Stack frames are reported by `make stack-report`, not restated here.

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
| Source manager | `src/source.c` | About 1.1 MiB | `files[256]` of `path[4096]` plus per file metadata; the wave 1 fixed capacity bound, documented as a resource guard; a later wave replaces the table with arena growth |
| Lexer state | `src/lexer.c` | About 80 B | One active lexer; suspensions live in caller snapshots |
| Interner state | `src/interner.c` | About 120 B | Pointers into its four arenas |
| Macro table state | `src/macro.c` | About 160 B | Pointers into its six arenas |
| Macro expander state | `src/macro.c` | About 250 B | Includes the 64 entry blue paint array |
| Preprocessor state | `src/preprocessor.c` | About 9 KiB | Includes the fixed `relex_buf[4096]` and `desplice_buf[4096]` windows (design section 4 fixed algorithmic windows, reused per call) |
| Compiler options | `src/compiler.c` | About 3 KiB | Sixty four borrowed `-I` slices and one hundred twenty eight borrowed `-D` and `-U` slices; argv bytes, no copies |
| Test registry | `tests/scstd/registry.c` | About 38 KiB | Fixed capacity tables: 256, 256, 128, and 512 `SC_Test` entries |

## 5. Arena roles

Every arena below is initialized with zero hints and grows through checked doubling. Blocks are reused before new mappings are requested (`scstd/arena.c` policy). The spellings ledgers record block origins so byte offsets stay resolvable across block boundaries.

| Arena | Owner | Lifetime | Contents |
|---|---|---|---|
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
| Source manager file table | Distinct registered paths | 256 with a loud resource diagnostic; identical paths share one entry |
| Interner, macro table arenas | Distinct spellings and macros | Address space; checked arithmetic |
| Directive line buffers | One logical line | Arena growth per line, rewound after the line |

No structure in the compiler retains a whole translation unit of tokens or a whole function of instructions (design section 15 prohibitions). The expanded token stream is produced one token at a time.

## 8. Overlay and reuse decisions

| Region | Reuse decision | Reason |
|---|---|---|
| Preprocessor scratch | Reused for every directive line | Phase lifetimes never overlap |
| Expander scratch and its spelling and meta arenas | Rewound as one unit | Argument and invocation lifetimes end together |
| Interner bucket arenas | Alternating active and staging roles | The `scstd` hash growth discipline; historical bucket arrays never accumulate |
| `relex_buf`, `desplice_buf` | One fixed window each | One paste or one spelling resolution at a time |
| Lexer singleton | Suspended by snapshot during includes and relex | One file lexed at a time; snapshots are values, not second instances |

## 9. Unreused storage report

ACS section 66.4 requires every region that cannot be overlaid to state the exact reason.

| Region | Reason it stays distinct |
|---|---|
| Interner spelling and entry arenas | Live for the whole TU; every later phase reads interned spellings |
| Macro table record and spelling arenas | TU lifetime by contract; definitions outlive every invocation |
| Expander scratch during an active chain | Invocation arguments are live while their substitution is rescanned; the table arenas are TU lifetime and cannot serve |
| All included mappings at once | Diagnostic and spelling services may address any earlier file; releasing a mapping early would invalidate token references held by the future parser ring |
| Source manager file table | Address stability for file ids across the TU |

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

The interner, macro table, and expander arena totals are not yet reported by `--stats`; scstd arenas do not track reused bytes (design section 4.4 lists the quantities; the counters are a wave 3 item recorded in `plan.md`).

## 12. Revision history

| Version | Description |
|---|---|
| 1.0 | Wave 2 publication: full inventory of static instances, arena roles, mappings, and reuse decisions. |
