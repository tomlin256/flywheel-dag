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

As planned, in `89ea72a`, with three changes to the plan's wiring. The copy is build-tools v1.0.0, commit `d36663f`.

- **Mac** (CMake 4.5.1, AppleClang 21.0.0): relwithdebinfo 145 of 145, with the clang-tidy gate on (LLVM 23.1.7);
  release 93 of 93; debug 93 of 93; asan 96 of 96; tsan 95 of 95. Each tree lost `test_clang_tidy_module`, gained
  `test_clang_tidy_config`, and lost nothing else.
- **`ubuntu-dev`** (CMake 4.4.5, GCC 13.3): relwithdebinfo 144 of 144, with the clang-tidy gate on (LLVM 23.1.6); the
  benchmark's invariants the same; asan 96 of 96; tsan 94 of 94. Those runs held the release's commit untagged, so they
  left out `test_build_tools_copy`, which refuses an untagged copy; with the tag's copy it passes in every tree on both
  hosts.
- **The gate** has 52 tests on both hosts, before and after: the same 45 units, each named by its path
  (`clang_tidy_tests_<stem>` for 38, `clang_tidy_examples_<stem>` for 4, `clang_tidy_benchmarks_<stem>` for 3),
  `clang_tidy_canary_own_header` where `clang_tidy_canary_engine_header` was, and `clang_tidy_headers_alone`. A unit's
  command differs only in `--config-file=<root>/.clang-tidy` and the SDK given by `--extra-arg-before`; no unit has a
  finding.
- **Hand-made changes:** `.clang-tidy` without `ExcludeHeaderFilterRegex` fails `test_clang_tidy_config` and, with the
  tool, `clang_tidy_canary_dependency_header`; `benchmarks` or `tests` left out of the header filter fails
  `test_clang_tidy_config`, naming the headers; `|| true` after the workflow's ctest run fails `test_ci_clang_tidy`; the
  call moved above the benchmarks' `add_subdirectory` fails `test_clang_tidy_config` and six cases of
  `test_clang_tidy_wiring`; the tool resolved after the fetches, the tests-off refusal removed, the tool resolved or the
  call made in a subproject, `EXCLUDE` dropped, another `OWN_HEADER_DIR` and `MAJOR 22` each fail
  `test_clang_tidy_wiring`; the root's major alone moved to 22 fails `test_ci_clang_tidy`; the call made with the tests
  off fails `test_strict_configure`.
- **The call is made where the tests are on** (`_flywheel_dag_top_level AND FLYWHEEL_DAG_BUILD_TESTS`), not at the top
  level alone: the copy refuses an `EXCLUDE` directory that does not exist, whatever the tool, and
  `test_strict_configure` configures a copy of the root with the tests off and no `tests/sanitizer_canary`. A configure
  with the tests off does not check the call's arguments; every other configure and `test_clang_tidy_wiring` do.
- **`clang_tidy_headers_alone`** takes a unit's arguments from `ARGS_OUT`, which carry `--config-file`, and refuses a
  run without one; `tests/check_headers_alone.cmake` takes no `CONFIG_FILE`, since clang-tidy refuses `--config-file`
  given twice. The LLVM major is `_flywheel_dag_llvm_major`, set in the root's top block before the fetches, and
  `tests/CMakeLists.txt` passes it as `MAJOR` to the workflow and wiring checks.
- The workflow's steps did not change, since the copy's check passes on them; its comments name the copy's files.
  `README.md`'s clang-tidy paragraph and `CLAUDE.md` name the copy's module; `CLAUDE.md` is 6473 bytes. The plans of
  earlier work still name the deleted files, as their records.
