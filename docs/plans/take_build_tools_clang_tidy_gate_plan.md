# Take build-tools v1.0.0: the clang-tidy gate comes from the copy

**Status: Approved (2026-12-14)** with build-tools'
[plan clang-tidy-gate](https://github.com/tomlin256/build-tools/blob/v1.0.0/docs/plans/clang-tidy-gate.md), whose step
7 this is.

Closes [flywheel-dag#113](https://github.com/tomlin256/flywheel-dag/issues/113).

## Change

- `cmake/shared/` moves from build-tools v0.5.0 to v1.0.0, written by its `tools/vendor.cmake`; it is never edited in
  place.
- The root keeps `FLYWHEEL_DAG_CLANG_TIDY` and `FLYWHEEL_DAG_CLANG_TIDY_ARGS`, their defaults, and its refusal
  where the tool is set and the tests are off. Where it resolves the tool, at the top level and before its fetches, it
  includes the copy's `modules/build_tools_clang_tidy.cmake` and calls `build_tools_get_clang_tidy(<out> REQUESTED
  "${FLYWHEEL_DAG_CLANG_TIDY}" GENERATOR "${CMAKE_GENERATOR}" OPTION_NAME FLYWHEEL_DAG_CLANG_TIDY)` in place of its own
  checks of the generator and the tool. It sets the LLVM major, 23, in one variable before `add_subdirectory(tests)`.
- After its last `add_subdirectory` the root calls `build_tools_add_clang_tidy_tests(TOOL <tool> MAJOR <major>
  OWN_HEADER_DIR <dir> ARGS ${FLYWHEEL_DAG_CLANG_TIDY_ARGS} EXCLUDE tests/sanitizer_canary RESERVE
  clang_tidy_headers_alone ARGS_OUT <var>)`, `<dir>` being its header directory below `include/`, and registers
  `clang_tidy_headers_alone`, which stays this project's, with the arguments that `ARGS_OUT` gives.
- Each unit's test is named by its path below the root (`clang_tidy_tests_<stem>`, `clang_tidy_examples_<stem>`,
  `clang_tidy_benchmarks_<stem>`), and the own header's canary is `clang_tidy_canary_own_header`. Every run reads the
  root's `.clang-tidy` by `--config-file`. The workflow selects `^clang_tidy_`, as it does; the README's list of tests
  follows.
- `.clang-tidy` gains `ExcludeHeaderFilterRegex: '/_deps/'`, which keeps out the dependency's canary, now below a
  `/tests/` that the filter admits.
- `test_clang_tidy_config` runs the copy's `checks/check_clang_tidy_config.cmake` with
  `HEADER_DIRS=include;tests;examples;benchmarks` and the call's `OWN_HEADER_DIR`. `test_ci_clang_tidy` runs the copy's
  `checks/check_clang_tidy_workflow.cmake` over `.github/workflows/clang-tidy.yml` with its two legs, the strict
  configure flags as `CONFIGURE_WITH` and the major's variable as `MAJOR`; the workflow changes only where that check
  asks.
- `tests/check_clang_tidy_wiring.cmake` keeps its cases of the real root and gains cryptocogs': a tool that is not there
  and the tests off are refused, and the gate is inert in a subproject.
- Deleted, since build-tools holds their rules and cases: `cmake/flywheel_dag_clang_tidy.cmake`,
  `tests/check_clang_tidy_units.cmake`, `tests/check_clang_tidy_module.cmake` (`test_clang_tidy_module`),
  `tests/check_ci_clang_tidy.cmake`, `tests/clang_tidy_canary/` and the stub part of
  `tests/check_clang_tidy_wiring.cmake`. `test_ci_paths` drops `tests/clang_tidy_canary` from `INPUTS`. The comments
  and documents that name a deleted file name the copy's.
- `CLAUDE.md` changes only by replacing text, within its 6500 bytes.

## Steps

One step, one commit, made after v1.0.0 is tagged. Before the tag, the step runs over the release's commit, copied
untagged, as build-tools' step 6 rehearses it; only `test_copy` refuses that copy.

1. Everything above.
   - **Tests:** `test_clang_tidy_config` is new; `test_ci_clang_tidy` runs the copy's check;
     `test_clang_tidy_wiring` keeps its real-root cases and gains three; `test_clang_tidy_module` goes.
   - **Done:** the full build and ctest pass on the Mac and, in `ubuntu-dev`, in every configuration its workflows
     build. `ctest -R '^clang_tidy_'` with the gate on passes on the Mac with Homebrew's clang-tidy 23 and in
     `ubuntu-dev` with clang-tidy 23, with as many unit tests as before, each unit's findings the same under the copy's
     command as under the old one.

## Self-review

- **The units' tests are renamed.** The workflow selects `^clang_tidy_`; the count is compared before and after, and the
  README's list is rewritten.
- **The units' runs change:** `--config-file`, the order of the arguments, and the SDK by `--extra-arg-before`. The same
  root `.clang-tidy` is read and no unit is below another; each unit's findings are compared before and after.
- **The dependency's canary moves inside the filter:** without the exclusion it fails, which is what it is for.
- **`OFF`, a true value and Ninja Multi-Config become configure errors:** no preset, workflow or test passes any of
  them.
- **A tree below a directory that the filter names** (`tests`, `examples`, `benchmarks`) fails
  `clang_tidy_canary_own_header`: the trees are `build/<preset>` in the checkout.
- **`CLAUDE.md` is 6464 of its 6500 bytes.** Its edits replace text; `test_claude_md_budget` is the judge.

## Outcome
