# spaceyC build (design section 13; plan.md gate table)
#
# Wave 2: wave 1 plus the M2 preprocessor stack (interner, macro
# engine, pp expression evaluator, preprocessor core) and its tests.
# Wave 1 delivered the scstd arena/OS layer, source manager, lexer.
# Wave 3 adds the M3 semantic tables (type and symbol modules) and
# their tests.

CC      ?= gcc
GCOV    ?= gcov
CSTD    ?= -std=c2x
OPT     ?= -O2
WARN    := -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow \
           -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition \
           -Wredundant-decls -Wcast-qual -Wwrite-strings
INCLUDE := -I. -Iscstd -Isrc
# An environment CFLAGS would silently REPLACE the whole strict set
# (warnings included). Refuse to build in that case: override CSTD or
# OPT individually, or pass CFLAGS='...' on the COMMAND LINE (as the
# check/coverage targets do) with the full warning set included.
ifeq ($(origin CFLAGS),environment)
  ifeq ($(filter $(WARN),$(CFLAGS)),)
    $(error refusing to build: environment CFLAGS lacks the required warning set; see the comment above)
  endif
endif
CFLAGS  ?= $(CSTD) $(OPT) $(WARN) $(INCLUDE)
LDFLAGS ?=

BUILD   := build
BIN     := $(BUILD)/spaceyc

SCSTD_SRC := scstd/arena.c scstd/memory.c scstd/string.c scstd/buffer.c \
             scstd/hash.c scstd/file_posix.c scstd/diagnostic.c
SRC_SRC   := src/main.c src/compiler.c src/source.c src/lexer.c \
             src/lexer_kwtable.c src/interner.c src/macro.c \
             src/preprocessor.c src/pp_expr.c src/type.c src/symbol.c \
             src/declarator.c src/parser.c \
             src/target.c src/target_x86_64.c src/instruction.c \
             src/instruction_effects.c src/instruction_select.c \
             src/regalloc.c src/expression.c src/expression_const.c \
             src/assembly.c

SCSTD_OBJ := $(patsubst scstd/%.c,$(BUILD)/scstd/%.o,$(SCSTD_SRC))
SRC_OBJ   := $(patsubst src/%.c,$(BUILD)/src/%.o,$(SRC_SRC))

TEST_SRC := tests/scstd/arena_test.c tests/scstd/memory_test.c \
            tests/scstd/string_test.c tests/scstd/buffer_test.c \
            tests/scstd/hash_test.c tests/scstd/file_test.c \
            tests/scstd/diagnostic_test.c tests/scstd/registry.c \
            tests/lexer/lexer_test.c tests/lexer/token_test.c \
            tests/source/source_test.c \
            tests/preprocessor/interner_test.c \
            tests/preprocessor/macro_test.c \
            tests/preprocessor/pp_expr_test.c \
            tests/preprocessor/preprocessor_test.c \
            tests/types/type_test.c \
            tests/types/symbol_test.c \
            tests/types/semantic_test.c \
            tests/parser/declarator_test.c \
            tests/parser/parser_test.c \
            tests/regalloc/regalloc_test.c \
            tests/backend/instruction_test.c \
            tests/backend/assembly_test.c \
            tests/selector/select_test.c \
            tests/backend/effects_test.c \
            tests/target/target_test.c \
            tests/parser/expression_test.c \
            tests/unit/process_test.c \
            tests/unit/manifest_test.c \
            tests/unit/adapter_test.c \
            tests/unit/differential_test.c \
            tests/unit/reduction_test.c \
            tests/unit/config_test.c \
            tests/unit/scheduler_test.c \
            tests/unit/reporting_test.c \
            tests/unit/storage_test.c \
            tests/unit/generator_test.c \
            tests/harness_main.c
TEST_BIN := $(BUILD)/test_all
TEST_LIB_SRC := src/test_harness.c
TEST_LIB_OBJ := $(patsubst src/%.c,$(BUILD)/src/%.t.o,$(TEST_LIB_SRC))

# ctest: the C23 testing framework (wave 4). The ctest BINARY links
# every framework source; the TEST binary links every source except
# main.c (its own main) and runner.c (its suites arrive with the core
# unit tests). Same strict flag set as the compiler.
CTEST_BIN := $(BUILD)/ctest
CTEST_COMPILE_SRC := testing/core/test_types.c testing/core/helpers.c \
             testing/core/config.c testing/core/registry.c \
             testing/core/scheduler.c testing/core/runner.c \
             testing/core/main.c \
             testing/reporting/summary.c testing/reporting/render.c \
             testing/compiler/compiler.c testing/compiler/flags.c \
             testing/compiler/candidate.c testing/compiler/gcc.c \
             testing/compiler/clang.c \
             testing/execution/process.c testing/execution/capture.c \
             testing/execution/timeout.c testing/execution/workspace.c \
             testing/platform/platform.c testing/platform/filesystem_posix.c \
             testing/platform/clock_posix.c testing/platform/process_posix.c \
             testing/corpus/manifest.c testing/corpus/import.c \
             testing/corpus/tags.c testing/corpus/provenance.c \
             testing/storage/jsonl.c testing/storage/result_store.c \
             testing/storage/failure_store.c \
             testing/differential/normalize.c testing/differential/compare.c \
             testing/differential/oracle.c \
             testing/reduction/reducer.c testing/reduction/predicates.c \
             testing/reduction/minimize.c \
             testing/fuzz/generator.c testing/fuzz/custom23.c \
             testing/fuzz/rawbytes.c testing/fuzz/emi.c \
             testing/fuzz/csmith_adapter.c testing/fuzz/yarpgen_adapter.c \
             testing/fuzz/replay.c testing/fuzz/seed_store.c
CTEST_COMPILE_OBJ := $(patsubst testing/%.c,$(BUILD)/ct/%.o,$(CTEST_COMPILE_SRC))
CTEST_LIB_SRC := $(filter-out testing/core/main.c testing/core/runner.c,$(CTEST_COMPILE_SRC))
CTEST_LIB_OBJ := $(patsubst testing/%.c,$(BUILD)/testing/%.t.o,$(CTEST_LIB_SRC))

COVERAGE_DIR := coverage

.PHONY: all test check clean stack-report smoke coverage audit

all: $(BIN)

$(BIN): $(SCSTD_OBJ) $(SRC_OBJ)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(BUILD)/scstd/%.o: scstd/%.c
	@mkdir -p $(BUILD)/scstd
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/src/%.o: src/%.c
	@mkdir -p $(BUILD)/src
	$(CC) $(CFLAGS) -c $< -o $@

# --- tests -------------------------------------------------------------

# The test binary defines its own main (tests/harness_main.c), so the
# compiler entry point src/main.o must not be linked in.
TEST_OBJ := $(filter-out $(BUILD)/src/main.o,$(SCSTD_OBJ) $(SRC_OBJ))

# Sanitized test objects reuse the test flags; SANTEST injects the
# sanitizer options into every test-object rule when set (make check).
SANTEST ?=
# Test objects build with the SAME strict warning set and -O2 as the
# production objects (plan.md build gate covers compiler AND test
# binaries); SANTEST injects sanitizer/coverage flags when set.
TEST_FLAGS := $(CSTD) -O2 $(WARN) $(SANTEST) $(INCLUDE)

$(BUILD)/%.t.o: tests/%.c
	@mkdir -p $(dir $(BUILD)/$*)
	$(CC) $(TEST_FLAGS) -c $< -o $@

$(BUILD)/testing/%.t.o: testing/%.c
	@mkdir -p $(dir $@)
	$(CC) $(TEST_FLAGS) -Itesting/include -c $< -o $@

$(BUILD)/src/%.t.o: src/%.c
	@mkdir -p $(BUILD)/src
	$(CC) $(TEST_FLAGS) -c $< -o $@

$(TEST_BIN): $(TEST_OBJ) $(TEST_LIB_OBJ) $(CTEST_LIB_OBJ) $(patsubst tests/%.c,$(BUILD)/%.t.o,$(TEST_SRC))
	$(CC) $(TEST_FLAGS) -Itesting/include -o $@ $(TEST_OBJ) $(TEST_LIB_OBJ) $(CTEST_LIB_OBJ) $(patsubst tests/%.c,$(BUILD)/%.t.o,$(TEST_SRC))

test: $(TEST_BIN)
	$(TEST_BIN)

$(BUILD)/ct/%.o: testing/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) $(OPT) $(WARN) $(INCLUDE) -Itesting/include -c $< -o $@

$(CTEST_BIN): $(SCSTD_OBJ) $(CTEST_COMPILE_OBJ)
	$(CC) $(CSTD) $(OPT) $(WARN) $(INCLUDE) -Itesting/include -o $@ $(SCSTD_OBJ) $(CTEST_COMPILE_OBJ)

ctest: $(CTEST_BIN)

# The commit-profile framework self check: harness suites, the curated
# corpus, and regressions through the real pipeline, plus a bounded
# fuzz smoke. REAL fuzz campaigns are LOCAL ONLY (scripts/run_fuzz.sh;
# too heavy for CI by design).
ctest-check: $(BIN) $(CTEST_BIN)
	$(CTEST_BIN) run --suite c23 --root . --jobs 4
	$(CTEST_BIN) run --suite regression --root . --jobs 4
	$(CTEST_BIN) fuzz --generator custom23 --iterations 20 --seed 1 --jobs 2

# Regenerate the checked in target description outputs (design
# 9.2: the generator is the single source; CI diffs). The
# generator itself is build tooling (outside the audited compiler
# core) and compiles with a relaxed host flag set.
regen-targets: targets/gen_target_tables.c
	@mkdir -p $(BUILD)
	gcc -std=c2x -O2 -Wall -Wextra -Werror -Wpedantic -Isrc -Iscstd \
		-o $(BUILD)/gen_target_tables targets/gen_target_tables.c
	$(BUILD)/gen_target_tables .

.PHONY: ctest ctest-check regen-targets

check:
	$(MAKE) clean-build
	$(MAKE) CFLAGS='$(CSTD) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) $(INCLUDE)' SANTEST='-fsanitize=address,undefined -fno-omit-frame-pointer' test
	$(MAKE) clean-build

stack-report:
	@mkdir -p $(BUILD)
	$(CC) $(CSTD) $(OPT) $(WARN) $(INCLUDE) -fstack-usage -c scstd/arena.c -o $(BUILD)/arena.su.o
	@for f in $(SCSTD_SRC) $(SRC_SRC); do \
		o=$(BUILD)/su_$$(basename $${f%%.c}).o; \
		$(CC) $(CSTD) $(OPT) $(WARN) $(INCLUDE) -fstack-usage -c $$f -o $$o || exit 1; \
	done
	@echo 'stack usage summary:'; cat $(BUILD)/su_*.su | sort -k1 | awk '{print}' 
	# The .su line is "file:line[:col]:function size type"; the
	# size is the second to last field under every emitted format
	# (gcc added the column field, shifting fixed column indexes).
	@echo 'max frame sizes:'; cat $(BUILD)/su_*.su | awk '{print $$(NF-1)}' | sort -rn | head -5
	@rm -f $(BUILD)/su_*.o $(BUILD)/arena.su.o

audit: scripts/audit_allocations.sh
	./scripts/audit_allocations.sh

# Wave-2 smoke: exercises the wave-2 CLI surface end to end. The
# header fixture carries a guard and a macro; smoke.c exercises a
# quoted include, #define, #if arithmetic, and a -D CLI define. The
# include operand "smoke.h" resolves through the -I build path (and
# through the quoted-include directory rule for the runs without -I).
# Each recipe line fails the target on a nonzero exit status.
smoke: $(BIN)
	printf '%s\n' '#ifndef SMOKE_H' '#define SMOKE_H' '#define SMOKE_VALUE 42' '#endif' > $(BUILD)/smoke.h
	printf '%s\n' '#include "smoke.h"' '#define SMOKE_LOCAL SMOKE_VALUE + 1' '#if SMOKE_LOCAL > 40' 'int smoke_local;' '#endif' '#if CLI_MACRO' 'int cli_macro_used;' '#endif' > $(BUILD)/smoke.c
	$(BIN) --version
	$(BIN) -fsyntax-only $(BUILD)/smoke.c
	$(BIN) -E $(BUILD)/smoke.c
	$(BIN) -fsyntax-only -D CLI_MACRO=1 -I $(BUILD) $(BUILD)/smoke.c
	printf 'int smoke_local ;\nint cli_macro_used ;\n' > $(BUILD)/smoke.expect
	$(BIN) -E -D CLI_MACRO=1 -I $(BUILD) -o $(BUILD)/smoke.i $(BUILD)/smoke.c
	cmp $(BUILD)/smoke.i $(BUILD)/smoke.expect
	printf '#define SPLICE_STR "a\\\nb"\nSPLICE_STR\n' > $(BUILD)/smoke_splice.c
	printf '"ab"\n' > $(BUILD)/smoke_splice.expect
	$(BIN) -E -o $(BUILD)/smoke_splice.i $(BUILD)/smoke_splice.c
	cmp $(BUILD)/smoke_splice.i $(BUILD)/smoke_splice.expect
	$(BIN) -E -o $(BUILD)/missing_dir_out.i $(BUILD)/no_such.c > /dev/null 2>&1; [ $$? -eq 2 ]

coverage:
	# Start with a clean report directory: the no-gcovr fallback
	# below copies raw .gcda/.gcno artifacts into $(COVERAGE_DIR)/raw,
	# and a later gcovr run scans the tree and chokes on those stale
	# files (found during the wave 3 checkpoint 3 gate rerun).
	rm -rf $(COVERAGE_DIR)
	$(MAKE) clean-build
	$(MAKE) CFLAGS='$(CSTD) -O0 --coverage $(WARN) $(INCLUDE)' SANTEST='--coverage' $(BIN) test || { $(MAKE) clean-build; exit 1; }
	if command -v gcovr >/dev/null 2>&1; then \
	    mkdir -p $(COVERAGE_DIR) && gcovr -r . --exclude 'tests/.*' --gcov-executable $(GCOV) --txt $(COVERAGE_DIR)/coverage.txt --fail-under-line 0 || { cat $(COVERAGE_DIR)/coverage.txt; $(MAKE) clean-build; exit 1; }; \
	    cat $(COVERAGE_DIR)/coverage.txt; \
	else \
	    mkdir -p $(COVERAGE_DIR)/raw && find $(BUILD) -name '*.gcda' -o -name '*.gcno' | xargs -r -I{} cp {} $(COVERAGE_DIR)/raw/ 2>/dev/null; \
	    echo 'gcovr not installed: no threshold gate ran; raw .gcda/.gcno artifacts were copied to $(COVERAGE_DIR)/raw'; \
	fi
	$(MAKE) clean-build

clean-build:
	rm -rf $(BUILD)

clean: clean-build
	rm -rf $(COVERAGE_DIR)
