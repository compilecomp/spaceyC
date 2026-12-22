# spaceyC

spaceyC is a C23 compiler built for minimal memory environments such as space hardware and embedded devices. The compiler constructs no abstract syntax tree and no architecture neutral intermediate representation: it streams source text into concrete target instructions. The full design contract is `design.md`; the working standard is `C standard.md`.

## Status

| Wave | Milestones | State |
|---|---|---|
| 1 | M0 scstd (arena, memory, string, hash, buffer, file, diagnostics) and M1 source manager and lexer | Complete, CI green |
| 2 | M2 streaming preprocessor: includes, object and function macros, conditionals, `#if` expressions | Complete, CI green |
| 3 | M3 types and the symbol table | Not started |

The command line interface implements `-fsyntax-only`, `-E`, `-I`, `-D`, `-U`, `-o`, `-O0`, `-g0`, `--stats`, and `--version`. Every other option in `design.md` section 10 is rejected with an explicit diagnostic; nothing is silently ignored.

## Build and test

The compiler and every test binary build under `-std=c2x -O2` with the full strict warning set from the `Makefile`; environment `CFLAGS` lacking that set is refused.

```sh
make                # strict build (build/spaceyc)
make test           # every unit suite
make check          # ASan and UBSan builds run every suite
make audit          # allocation audit (no heap calls, no stdio in the compiler)
make stack-report   # per function stack usage
make coverage       # coverage build and report
make smoke          # end to end preprocessor checks
```

## Repository layout

| Path | Contents |
|---|---|
| `scstd/` | Compiler support library: arenas, memory, strings, buffers, hashes, files, diagnostics |
| `src/` | Compiler: source manager, lexer, interner, macro engine, preprocessor, expression evaluator, driver |
| `tests/` | Unit suites for every module, run by one registry |
| `scripts/` | Allocation audit |
| `design.md`, `C standard.md`, `doc standards.md`, `plan.md`, `storage map.md` | Design specification, engineering standard, documentation standard, implementation plan, storage inventory |

## Development method

Each wave follows `plan.md`: contracts are frozen first, five agents implement in parallel against the frozen headers, the local gates run, a five agent review board reads the standards and the code and classifies every finding per the defect taxonomy, every finding is fixed, documentation is updated, and the wave is pushed with remote CI green.
