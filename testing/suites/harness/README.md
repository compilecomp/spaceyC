# Harness self tests

The harness suite is the unit test set wired into build/test_all
through the same registry as the compiler suites (process, manifest,
adapter, differential, reduction, config, scheduler, reporting,
storage, generator). scripts/ctest_selfcheck.sh runs the framework
end to end; the bounded fuzz smoke there is the CI profile. REAL
fuzz campaigns are local only (scripts/run_fuzz.sh).
