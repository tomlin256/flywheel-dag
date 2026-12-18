# Temporal forward sensitivities

**Status: Done.** Implements [flywheel-dag#81](https://github.com/tomlin256/flywheel-dag/issues/81).

## Problem

`Tape` and `TangentNode` record local partials at the current held state. For a stateful
time-series node, this answers how its last output changes with the latest sample while holding
the state fixed; it does not carry the direction through earlier samples that formed that state.

## Design

Add `aad::TemporalTangentNode` as a separate evaluation-time API. It tracks fixed seed directions
while its roots pull the graph, and advances a stateful node's tangent only once for a given
logical source generation. Input sources distinguish delivered generations from repeated clean
pulls; repeated roots or operation evaluations do not advance time-series tangent state again.
Ordinary differentiable ops use their local partials. `ConditionNode` uses its selected branch;
opaque compute functors and structured or discrete outputs remain barriers.

Supported temporal rules are supplied for EWMANode, RollingStats, RollingSumNode,
EWMATickRateNode, DeltaNode<double>, DelayNode<double>, ZScoreNode, OutlierGateNode and
RateLimiterNode<double>. Temporal sensitivities are runtime-only: when restored state is
evaluated, accumulated tangent history is cleared.

The explicit precondition is that tracking starts before the graph's first sample and the temporal
node pulls each sample before another graph evaluation consumes it. Upstream values must remain
stable through the update and its tangent callback. `Tape` and `TangentNode` keep their existing
local-current-sample semantics.

## Validation

Focused tests cover temporal state propagation, differentiable-operation chains, barriers,
repeated-root de-duplication, and restore reset. The change leaves the per-node `NodeBase` layout
unchanged; source generations are held only by the temporal tracker.
