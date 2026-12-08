# Take build-tools v0.1.0: the target options and their checks come from one copy

**Status: Done (2026-12-08).** Approved with build-tools'
[plan shared-build-tooling](https://github.com/tomlin256/build-tools/blob/v0.1.0/docs/plans/shared-build-tooling.md),
whose step 6 this is.

Closes [flywheel-dag#89](https://github.com/tomlin256/flywheel-dag/issues/89).

## Change

- `cmake/shared/` is a copy of build-tools v0.1.0 that its `tools/vendor.cmake` wrote, with a `MANIFEST`; it is never
  edited in place.
- The root includes `cmake/shared/modules/build_tools_target_options.cmake` and calls `build_tools_add_target_options`
  with the arguments it gave `flywheel_dag_add_target_options`.
- Deleted, since build-tools holds them and their cases: `cmake/flywheel_dag_target_options.cmake`,
  `tests/check_target_options.cmake`, `tests/check_non_target_directives.cmake` and its fixtures, and
  `tests/check_cmake_diagnostics.cmake`, whose spelling half is the copy's `check_strict_flags` and whose probes of CMake
  run in build-tools.
- Tests: `test_build_tools_copy` (new), `test_non_target_directives` (the copy's check, exempting the copy and
  `check_strict_configure.cmake`), `test_strict_flags` (in place of `test_cmake_diagnostics`, the same five files);
  `test_strict_configure` stays. CI runs the copy's `check_copy_tag` on both runners.
- Documents: README says where the function comes from and how to move the copy's tag; `CLAUDE.md` says the copy is
  never edited. The `CLAUDE.md` budget holds: a sentence that README already states is dropped from it.
- The module's two changes over this repo's copy resolve flywheel-dag#87: with `IN`, a dependency that a named directory
  fetches gets nothing, and the directive scan skips `.claude/`, `.cache/` and `node_modules/`.

## Done when

1. The `compile_commands.json` and every `link.txt` of the relwithdebinfo, asan and tsan trees on the Mac, reduced to a
   file and its sorted arguments as flywheel-dag#84 compared them, are the same before and after.
2. The full build and `ctest` pass on the Mac and, in `ubuntu-dev`, in every configuration the workflows build.

## Self-review

- A check that reads the checkout also reads the copy. Before v0.1.0 was tagged, a copy was tried in a scratch clone with
  this change: the full build and tests passed but for the copy's own check, which refuses an untagged copy, and no check
  needed an exemption beyond the scan's.
- CI's copy step needs GitHub: an outage fails that step and nothing else.

## Outcome

As planned. The copy is v0.1.0, commit `fe0e82f` of build-tools.

- **Arguments:** every compile and link line of the three Mac trees is as before, with its arguments sorted and also in
  their own order (relwithdebinfo 68 units and 48 link files, asan 70 and 50, tsan 69 and 49).
- **Mac** (CMake 4.4.5): relwithdebinfo 153 of 153, with the clang-tidy gate on; asan 104 of 104; tsan 103 of 103.
- **`ubuntu-dev`** (GCC 13.3.0): relwithdebinfo 153 of 153, and the benchmark's invariants equal the committed file; asan
  105 of 105; tsan 103 of 103; the clang-tidy gate with clang-tidy 23, 52 of 52. The asan and tsan builds were first run
  with eight jobs, which the container's memory did not hold (the compiler was killed); with the workflow's four they
  passed.
- **CMake 4.5.1:** before the tag, a scratch clone with this change and the same payload passed `test_strict_configure`,
  with googletest's two warnings only.
- CI's new step, run from the root as written, passed on the Mac and in `ubuntu-dev`.
- No check of this repository needed an exemption beyond the directive scan's two.
- ctest lost `test_cmake_diagnostics`, `test_non_target_directives_fixtures` and `test_target_options`, and gained
  `test_build_tools_copy` and `test_strict_flags`.
