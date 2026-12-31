#!/bin/sh
# Framework self check (the CI profile; wave 4).
#
# Runs the ctest binary end to end: discovery, the curated corpus,
# regressions, and a BOUNDED fuzz smoke (20 iterations — acceptable
# in CI; REAL fuzz campaigns are local only, scripts/run_fuzz.sh).
# Exits nonzero on any unexpected failure.
set -e

make ctest
make

echo "== discovery =="
./build/ctest discover --root . | tail -1

echo "== curated corpus =="
./build/ctest run --suite c23 --root . --jobs 4

echo "== regressions =="
./build/ctest run --suite regression --root . --jobs 4

echo "== bounded fuzz smoke =="
CTEST_CC=./build/spaceyc ./build/ctest fuzz --generator custom23 \
    --iterations 20 --seed 1 --jobs 2

echo "== self check complete =="
