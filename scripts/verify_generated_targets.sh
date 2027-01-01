#!/bin/sh
#
# Regenerates the three target description artifacts into a
# temporary directory and fails when the checked in files differ
# (design section 9.2: CI regenerates all outputs and fails on any
# drift). Exit status 0 means the checked in artifacts are current.
#
# The generator is build tooling: plain gcc with -O2 and no warning
# gate is deliberate (it is outside the audited compiler core).

set -e
cd "$(dirname "$0")/.."

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

mkdir -p "$tmp/src" "$tmp/proof/generated" "$tmp/targets/x86_64"

gcc -std=c2x -O2 -I. targets/gen_target_tables.c -o "$tmp/gen_target_tables"
"$tmp/gen_target_tables" . "$tmp"

status=0
for artifact in src/target_x86_64.c \
                proof/generated/x86_64_target_description.lean \
                targets/x86_64/tables.md; do
    if cmp -s "$tmp/$artifact" "$artifact"; then
        echo "verify_generated_targets: $artifact matches"
    else
        echo "verify_generated_targets: $artifact DRIFTED from the .def files" >&2
        status=1
    fi
done

exit $status
