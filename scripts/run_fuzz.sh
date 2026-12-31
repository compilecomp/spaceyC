#!/bin/sh
# Local fuzz campaign driver (wave 4).
#
# POLICY: fuzz campaigns are LOCAL ONLY. They are too heavy for CI;
# CI runs the harness self tests, the curated corpus, and regressions
# (make ctest-check). This script drives bounded local campaigns
# against the ASan/UBSan-instrumented candidate and never deletes
# artifacts (failure preservation).
set -e

ITER_CUSTOM23="${ITER_CUSTOM23:-300}"
ITER_RAWBYTES="${ITER_RAWBYTES:-300}"
ITER_EMI="${ITER_EMI:-100}"
SEED="${SEED:-1}"
JOBS="${JOBS:-4}"

echo "== building the ASan/UBSan candidate (out of tree) =="
mkdir -p build-asan
gcc -std=c2x -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
    -Wall -Wextra -Werror -Wpedantic -Wconversion -Wshadow \
    -Wstrict-prototypes -Wmissing-prototypes -Wold-style-definition \
    -Wredundant-decls -Wcast-qual -Wwrite-strings \
    -I. -Iscstd -Isrc \
    -o build-asan/spaceyc scstd/*.c src/*.c

echo "== building ctest =="
make ctest

status=0
run_campaign() {
    generator="$1"
    iterations="$2"
    echo "== campaign: $generator ($iterations iterations, seed $SEED) =="
    if CTEST_CC=build-asan/spaceyc ./build/ctest fuzz \
        --generator "$generator" --iterations "$iterations" \
        --seed "$SEED" --jobs "$JOBS" --artifacts artifacts-fuzz; then
        echo "   campaign clean"
    else
        echo "   CAMPAIGN REPORTED FAILURES (see artifacts-fuzz/)"
        status=1
    fi
}

run_campaign custom23 "$ITER_CUSTOM23"
run_campaign rawbytes "$ITER_RAWBYTES"
run_campaign emi "$ITER_EMI"

# External generators run only when the tools are present; the
# harness reports the exact setup reason otherwise.
if command -v csmith >/dev/null 2>&1 || [ -n "$CSMITH" ]; then
    run_campaign csmith "${ITER_CSMITH:-50}"
else
    echo "== csmith not found: set CSMITH to the csmith executable =="
fi
if command -v yarpgen >/dev/null 2>&1 || [ -n "$YARPPATH" ]; then
    run_campaign yarpgen "${ITER_YARPPEN:-50}"
else
    echo "== yarpgen not found: set YARPPATH to the yarpgen executable =="
fi

if [ "$status" -ne 0 ]; then
    echo "== failures recorded; replay with: =="
    echo "   ./build/ctest replay --failure <failure-id>"
    exit 1
fi
echo "== all campaigns clean =="
