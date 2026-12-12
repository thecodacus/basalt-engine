---
name: run-tests
description: Use after any code change, when adding tests, or when a test or golden image fails.
status: active
---

# Run and write tests

## Run
1. Full run (required before committing): `Tools/run_all_tests.sh --preset debug`
   (`Tools/run_all_tests.ps1` on Windows). Every step must show PASS; SKIPPED is not acceptable
   for a commit.
2. Iterate quickly:
   - `ctest --preset debug -L Unit`;
   - a single test: `build/debug/bin/BasaltTests -tc="<exact test name>"`;
   - editor tests: `build/debug/bin/BasaltEditorTests -tc="<name>"`;
   - Lua feature tests: `build/debug/bin/BasaltEditor --headless --project Tests/Projects/FeatureTest/FeatureTest.bsproj --run-tests <filter>`.
3. On a machine without a GPU, install lavapipe (`sudo apt install mesa-vulkan-drivers`).

## Add a test
1. Find the system's table in Docs/design/13-Testing.md §13.3. If the behaviour you are adding is
   listed there, implement that exact test name. If it isn't, add a row to the table in the same PR.
2. Put it in `Tests/Basalt/<System>/<Class>Tests.cpp` (or `Tests/Editor/...`), in the suite the
   spec row names (`Unit`, `Gpu`, `Editor` or `Slow`).
3. Base it on the fixture from Docs/design/13-Testing.md §13.2 that matches the suite:
   `TestEnvironment` for `Unit`, `GpuTestContext` for `Gpu`, `HeadlessEditorFixture` for `Editor`.
4. If the test deliberately triggers an error log, declare it as expected first (§13.2.1).
5. Never sleep. Use `FakeClock` or frame stepping.

## A test fails
- Read the full output. `TestEnvironment` reports unexpected error logs by tag and message.
- Golden failure: open `build/<preset>/test-results/Goldens/<Name>.diff.png` and `.actual.png`.
  If the change is intended, regenerate with `Tools/update_goldens.sh` and show before/after in
  the PR. If not, fix the renderer.
- Coverage gate failure: the message lists the missing API entries, components or commands. Add
  calls to the FeatureTest Lua tests (`Tests/Projects/FeatureTest/Tests/*.test.lua`), fields to
  `AllFeatures.scene`, or RPC tests.
- Flaky test: tests must be deterministic. Find the source of nondeterminism (time, thread order,
  uninitialised data). Never add retries.
