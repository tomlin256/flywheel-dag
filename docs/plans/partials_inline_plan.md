# Inline partials storage

Issue: flywheel-dag#116.

## Design

Keep constructed entries in a vector and a separate count of the live prefix.
`add()` writes into an existing slot; an out-of-line cold path appends a slot
when the prefix fills the vector. The vector retains its normal growth policy,
and a reused `Partials` allocates nothing once it has seen as many entries as the
current node emits. A node may name the same input more than once, so the input
count is not an upper bound on the number of entries.

The small append is always inlined, independently of the translation unit's
inlining budget. `entries()` now returns `std::span<const Entry>` rather than
a vector reference; a caller that needs ownership must copy it. Clearing keeps
the constructed slots, and moving resets the source's live count. The existing
work vectors are unchanged.

Tests cover growth, clearing, duplicates, copying and reuse after moves. The
existing tape allocation test covers warm reuse by n-ary nodes. Both the tape
and reductions use the same `Partials` interface.

## Measurements

Against `0acad34`, Apple clang 21, arm64, `-O2`, `-ffp-contract=off`, in the
`bench_hot_path.cpp` object: instruction counts for `EWMANode`, `RollingStats`,
`RollingSumNode` and `ZScoreNode` `partials()` are respectively 39, 38, 34, 43
before and 31, 30, 27, 37 with this design. Counts include cold paths in each
function, not the separate growth function.

On the same Mac, one 200,000-cycle `gradient` row measured 401.5 ns/cycle before
and 403.3 after; `tangent` measured 421.6 and 439.3. These single readings are
noisy, not a performance guarantee. Both versions allocated zero per cycle and
the complete benchmark's exact invariants matched.

On GitHub Actions' Ubuntu 24.04 x86-64 runner, GCC 13.3.0 with the same
optimization and contraction flags gives 32, 42, 26, 33 before and 38, 48, 34,
41 after, in the same order. These are counts of the main function bodies;
separate cold clones and called functions are not counted. A larger body does
not by itself mean more work on the warm path: the old append can be called
out of line, while the new append's slot write is in the caller and only
growth goes out of line. The Linux build, tests and benchmark invariants passed
in [the measurement run](https://github.com/tomlin256/flywheel-dag/actions/runs/50343470885).

## Decision

Take the design: the warm append no longer depends on the unit's inlining
budget, and warm allocation and benchmark invariants are preserved. This costs
one count per `Partials`, larger GCC bodies in this unit, and a source
incompatibility for callers that require the vector return type. The timings
above do not establish a speedup.
