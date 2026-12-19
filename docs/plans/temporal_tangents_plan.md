# Temporal forward sensitivities

**Status: Done.** Implements [flywheel-dag#81](https://github.com/tomlin256/flywheel-dag/issues/81).

## Problem

`Tape` and `TangentNode` record local partials at the current held state. For a stateful
time-series node, this answers how its last output changes with the latest sample while holding
the state fixed; it does not carry the direction through earlier samples that formed that state.

## Design

Add `aad::TemporalTangentNode` as a separate evaluation-time API. It tracks fixed seed directions
while its roots pull the graph. Each completed evaluation stamps its tangent with the current
sweep, so repeated pulls do not advance history twice or require walking the node's ancestors.
Ordinary differentiable ops use their local partials. `ConditionNode` uses its selected branch;
opaque compute functors and structured or discrete outputs remain barriers. Retained samples
carry the barrier status with the tangent until they stop contributing.

Supported temporal rules are supplied for EWMANode, RollingStats, RollingSumNode,
EWMATickRateNode, DeltaNode<double>, DelayNode<double>, ZScoreNode, OutlierGateNode and
RateLimiterNode<double>. Temporal sensitivities are runtime-only: when restored state is
evaluated, earlier history is cleared without losing shared inputs evaluated in the current sweep.

The explicit precondition is that tracking starts before the graph's first sample and the temporal
node pulls each sample before another graph evaluation consumes it. Upstream values must remain
stable throughout the sweep of all roots. `Tape` and `TangentNode` keep their existing
local-current-sample semantics.

## Validation

Focused tests cover temporal state propagation, differentiable-operation chains, barriers,
repeated-root de-duplication, and both root orders after restore. The `bench_temporal_chain`
target compares two chain lengths. Sweep stamps live in the tracker, not in `NodeBase`.
