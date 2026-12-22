# spaceyC build (design section 13; plan.md gate table)
#
# Wave 1: scstd arena/OS layer + source manager + lexer (M0, M1).

CC      ?= gcc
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
             src/lexer_kwtable.c

SCSTD_OBJ := $(patsubst scstd/%.c,$(BUILD)/scstd/%.o,$(SCSTD_SRC))
SRC_OBJ   := $(patsubst src/%.c,$(BUILD)/src/%.o,$(SRC_SRC))

TEST_SRC := tests/scstd/arena_test.c tests/scstd/memory_test.c \
            tests/scstd/string_test.c tests/scstd/buffer_test.c \
            tests/scstd/hash_test.c tests/scstd/file_test.c \
            tests/scstd/diagnostic_test.c tests/scstd/registry.c \
            tests/lexer/lexer_test.c tests/lexer/token_test.c \
            tests/source/source_test.c tests/harness_main.c
TEST_BIN := $(BUILD)/test_all
TEST_LIB_SRC := src/test_harness.c
TEST_LIB_OBJ := $(patsubst src/%.c,$(BUILD)/src/%.t.o,$(TEST_LIB_SRC))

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
TEST_FLAGS := $(CSTD) -O1 -Wall -Wextra -Werror $(SANTEST) $(INCLUDE)

$(BUILD)/%.t.o: tests/%.c
	@mkdir -p $(dir $(BUILD)/$*)
	$(CC) $(TEST_FLAGS) -c $< -o $@

$(BUILD)/src/%.t.o: src/%.c
	@mkdir -p $(BUILD)/src
	$(CC) $(TEST_FLAGS) -c $< -o $@

$(TEST_BIN): $(TEST_OBJ) $(TEST_LIB_OBJ) $(patsubst tests/%.c,$(BUILD)/%.t.o,$(TEST_SRC))
	$(CC) $(TEST_FLAGS) -o $@ $(TEST_OBJ) $(TEST_LIB_OBJ) $(patsubst tests/%.c,$(BUILD)/%.t.o,$(TEST_SRC))

test: $(TEST_BIN)
	$(TEST_BIN)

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
	@echo 'max frame sizes:'; cat $(BUILD)/su_*.su | awk '{print $$3}' | sort -rn | head -5
	@rm -f $(BUILD)/su_*.o $(BUILD)/arena.su.o

audit: scripts/audit_allocations.sh
	./scripts/audit_allocations.sh

smoke: $(BIN)
	@echo 'int main(void) { return 0; }' > $(BUILD)/smoke.c
	$(BIN) --version
	$(BIN) -fsyntax-only $(BUILD)/smoke.c

coverage:
	$(MAKE) clean-build
	$(MAKE) CFLAGS='$(CSTD) -O0 --coverage $(WARN) $(INCLUDE)' SANTEST='--coverage' $(BIN) test || { $(MAKE) clean-build; exit 1; }
	if command -v gcovr >/dev/null 2>&1; then \
	    mkdir -p $(COVERAGE_DIR) && gcovr -r . --exclude 'tests/.*' --txt-metrics --txt-metrics-threshold 0 > $(COVERAGE_DIR)/coverage.txt 2>&1 || { cat $(COVERAGE_DIR)/coverage.txt; $(MAKE) clean-build; exit 1; }; \
	    cat $(COVERAGE_DIR)/coverage.txt; \
	else \
	    echo 'gcovr not installed: raw .gcda/.gcno artifacts remain under $(BUILD) for inspection'; \
	fi
	$(MAKE) clean-build

clean-build:
	rm -rf $(BUILD)

clean: clean-build
	rm -rf $(COVERAGE_DIR)
