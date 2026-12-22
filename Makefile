# spaceyC build (design section 13; plan.md gate table)
#
# Wave 1: scstd arena/OS layer + source manager + lexer (M0, M1).

CC      ?= gcc
CSTD    ?= -std=c2x
OPT     ?= -O2
WARN    := -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow \
           -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition \
           -Wredundant-decls -Wcast-qual -Wwrite-strings
INCLUDE := -Iscstd -Isrc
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
            tests/scstd/diagnostic_test.c \
            tests/lexer/lexer_test.c tests/lexer/token_test.c \
            tests/source/source_test.c tests/harness_main.c
TEST_BIN := $(BUILD)/test_all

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

$(BUILD)/%.t.o: tests/%.c
	@mkdir -p $(dir $(BUILD)/$*)
	$(CC) $(CSTD) -O1 -Wall -Wextra -Werror $(INCLUDE) -c $< -o $@

$(TEST_BIN): $(SCSTD_OBJ) $(SRC_OBJ) $(patsubst tests/%.c,$(BUILD)/%.t.o,$(TEST_SRC))
	$(CC) $(CSTD) -O1 -Wall -Wextra -Werror $(INCLUDE) -o $@ $(SCSTD_OBJ) $(SRC_OBJ) $(filter %.t.o,$^)

test: $(TEST_BIN)
	$(TEST_BIN)

check:
	$(MAKE) clean-build
	$(MAKE) CFLAGS='$(CSTD) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer $(WARN) $(INCLUDE)' test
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
	$(BIN) -fsyntax-only $(BUILD)/smoke.c || test $$? -eq 2

coverage:
	$(MAKE) clean-build
	$(MAKE) CFLAGS='$(CSTD) -O0 --coverage $(WARN) $(INCLUDE)' $(BIN) test || { $(MAKE) clean-build; exit 1; }
	gcovr -r . --exclude 'tests/.*' --txt-metrics --txt-metrics-threshold 0 || true
	@mkdir -p $(COVERAGE_DIR) 2>/dev/null || true
	$(MAKE) clean-build

clean-build:
	rm -rf $(BUILD)

clean: clean-build
	rm -rf $(COVERAGE_DIR)
