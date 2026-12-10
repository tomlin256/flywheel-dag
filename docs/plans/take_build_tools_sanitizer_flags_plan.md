# Take build-tools v0.3.0: the sanitizer flags, canary runner and coverage scan come from the copy

**Status: Done (2026-12-10).** Approved on 2026-12-09 with build-tools'
[plan sanitizer-flags](https://github.com/tomlin256/build-tools/blob/v0.3.0/docs/plans/sanitizer-flags.md), whose
step 5 this is.

Closes [flywheel-dag#95](https://github.com/tomlin256/flywheel-dag/issues/95).

## Change

- `cmake/shared/` moves from build-tools v0.2.0 to v0.3.0, written by its `tools/vendor.cmake`; it is never edited in
  place.
- The root includes the copy's `modules/build_tools_sanitizers.cmake` and calls `build_tools_get_sanitizer_flags` with
  `OPTION_NAME FLYWHEEL_DAG_SANITIZE`, in place of `cmake/flywheel_dag_sanitize.cmake`. The option, its `STRINGS`, the
  status line and the rule that only the top level reads the option stay. `check_presets` and `check_ci_sanitizers`
  include the copy's module.
- `test_sanitize_option` runs the copy's coverage scan on each mode's scratch tree, with `MIN_UNITS=5` and `UNITS_FROM`
  spdlog's sources.
- The canaries run the copy's `check_sanitizer_canary.cmake`, and `test_sanitizer_coverage` runs the copy's scan with
  `MIN_UNITS=40` and `MIN_EXECUTABLES=25`. Their names, sources and regexes stay.
- Deleted, since build-tools holds them and their cases: `cmake/flywheel_dag_sanitize.cmake`,
  `tests/check_sanitize_flags.cmake`, `tests/check_sanitizer_coverage.cmake`, `tests/run_sanitizer_canary.cmake` and
  `tests/check_sanitizer_scripts.cmake`, with `test_sanitize_flags` and `test_sanitizer_scripts`. The comments that
  name them name the copy's.
- `CLAUDE.md` changes only by replacing text, within its 6500 bytes.

## Steps

One step, one commit.

1. Everything above.
   - **Tests:** `test_sanitize_option`, the canaries and `test_sanitizer_coverage` are registered against the copy.
     `test_sanitize_flags` and `test_sanitizer_scripts` go; build-tools' `test_sanitizer_flags`,
     `test_sanitizer_canary` and `test_sanitizer_coverage` hold their cases.
   - **Done:** the `compile_commands.json` and every `link.txt` of the asan and tsan trees on the Mac have the same
     arguments as before the step, compared unit by unit and line by line. The full build and ctest pass on the Mac
     and, in `ubuntu-dev`, in every configuration the workflows build.

## Self-review

- **A compile or link argument could change.** The copy's lists are this repository's, in the same order, and the call
  sites do not move. The done line compares every argument.
- **The copy's scan is stricter.** It refuses an argument after one of the mode's options that undoes it. It reads each
  line of a `link.txt` as its own command, and reads a tree only where its `CMakeCache.txt` says it was configured.
  - Before v0.3.0 was tagged, it was run read-only over this repository's Mac trees. It passed with this repository's
    scan's counts: asan 70 units and 45 link lines, tsan 69 and 44.
  - It was also run over the Linux trees, through copies of their lists with the container's paths rewritten. They
    passed with 71 and 46, and 69 and 44.
  - A refusal here is a defect of this repository, fixed in the take with an issue, or a rule build-tools got wrong,
    fixed there first.
- **Scripts that include the copy's module in `cmake -P` mode run the one-copy guard,** which reads the copy's
  `VERSION`; the copy has it.
- **`CLAUDE.md` is 6472 of its 6500 bytes.** Its edits replace text; `test_claude_md_budget` is the judge.

## Outcome

As planned, in `ae9d04d`. The copy is build-tools v0.3.0, commit `92b2d06`.

- **Mac** (CMake 4.5.1): relwithdebinfo 145 of 145, with the clang-tidy gate on (LLVM 23.1.4); asan 96 of 96; tsan 95
  of 95. ctest lost `test_sanitize_flags` and `test_sanitizer_scripts` and gained none.
- **The arguments are the same as before.** The comparison went unit by unit and line by line:
  - the asan tree: 70 units (1739 arguments) and 50 `link.txt` files (55 lines, 45 of them link lines);
  - the tsan tree: 69 units (1651 arguments) and 49 files (54 lines, 44 of them link lines).

  `TargetDirectories.txt` is the same in both trees.
- **`ubuntu-dev`** (CMake 4.4.5, GCC 13.3.0): relwithdebinfo 145 of 145, with the clang-tidy gate on, and the
  benchmark's invariants equal the committed file; asan 97 of 97; tsan 95 of 95.
- **The scan sees a dependency left out.** On a scratch copy whose root gives the sanitizer options to `tests/` alone,
  `test_sanitize_option` fails: the copy's scan names 14 units per mode, spdlog's 7 among them. With
  `IN tests examples benchmarks`, it names exactly spdlog's 7.
- **A strict configure** (`-Werror=author -Werror=deprecated`, `FLYWHEEL_DAG_SANITIZE=asan`) in a scratch tree exits 0.
- Opened while taking it: flywheel-dag#96 (an unused variable in `tests/check_sanitize_option.cmake`) and
  flywheel-dag#97 (`test_sanitizer_coverage` in a Ninja sanitizer tree).
