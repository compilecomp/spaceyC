#!/bin/sh
# Replay every preserved fuzz failure in the local archive against
# the current build and report how many still reproduce. The
# architecture (failure management) keeps failure records forever;
# a fixed defect must show "not reproduced" on replay.
#
# Usage: CTEST_CC=<candidate> sh scripts/replay_archive.sh [root]
set -u

ROOT="${1:-artifacts-fuzz}"
CC="${CTEST_CC:-build-asan/spaceyc}"

total=0
reproduced=0
clean=0
errors=0

for dir in "$ROOT"/failures/failure-*; do
    [ -d "$dir" ] || continue
    id=$(basename "$dir")
    total=$((total + 1))
    out=$(CTEST_CC="$CC" ./build/ctest replay --artifacts "$ROOT" --failure "$id" 2>&1 | tail -1)
    case "$out" in
        *"not reproduced"*)
            clean=$((clean + 1))
            ;;
        *"reproduces"*|*"REPRODUCED"*)
            reproduced=$((reproduced + 1))
            echo "STILL REPRODUCES: $id"
            ;;
        *)
            errors=$((errors + 1))
            echo "REPLAY ERROR: $id: $out"
            ;;
    esac
done

echo "== replay archive summary =="
echo "total:     $total"
echo "not reproduced (fixed/does not reproduce): $clean"
echo "STILL REPRODUCING: $reproduced"
echo "errors:    $errors"

[ "$reproduced" -eq 0 ] && [ "$errors" -eq 0 ]
