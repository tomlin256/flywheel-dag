# Preserve RollingStats' Window Split in Snapshots

**Status: Done (2026-12-18), not released.**

Closes [flywheel-dag#114](https://github.com/tomlin256/flywheel-dag/issues/114).

## Problem

`RollingStats` snapshots held the samples and combined statistics, but not the split between the front and back.
A restore after the window turned over therefore followed different arithmetic and could diverge from the saved node.

## Fix

Save the active front size as `frontSize`. On restore, rebuild the front from that many oldest samples and the back
from the remaining samples. When an older snapshot has no `frontSize`, restore it with all samples in the back, as
before. Refuse a saved front size larger than the sample count before changing the node state.

The saved combined statistics remain the values published immediately after restore. The rebuilt front and back
continue the saved split on the next sample. `ZScoreNode` and `OutlierGateNode` use the same `RollingStats` state
save and restore.

## Validation

- `RollingStatsRestoredContinuesTheOriginal` compares mean and standard deviation exactly for 1,000 samples after
  snapshots taken before and after the window turns over.
- JSON snapshot tests cover the seven-key format, legacy snapshots without `frontSize`, and the restored-statistics
  behavior.
- `test_dag_state_store` and `test_json_state_store` pass with GCC 13.3 in the normal and x86-64-v3/FMA builds.

The cost of writing the extra key and rebuilding the split was not benchmarked.
