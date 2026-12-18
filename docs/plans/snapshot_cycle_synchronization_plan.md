# Serialize engine snapshots with cycles

Closes [flywheel-dag#107](https://github.com/tomlin256/flywheel-dag/issues/107).

## Problem

Saving inside a cycle can capture different outputs from different cycles. Saving or restoring
from another thread can race evaluation and node state. Rejecting cross-thread calls would leave
no way to save periodically while `run()` is active.

## Decision

Serialize each cycle and the whole save or restore, including discovery, store calls, and restore
publication, with one engine-owned recursive mutex. A recursive mutex allows the cycle thread to
reject a snapshot called from its own callback instead of deadlocking. Reject a nested snapshot or
cycle from store or node code too. Scope guards release the boundary on exceptions. Calls from
other threads wait, including while the engine is idle, and multiple snapshots serialize.

The boundary does not make direct graph access, registration, store replacement, or a store shared
across engines thread-safe. A caller must not hold a lock a cycle needs while waiting. Restore marks
outputs due but does not wake `run()`; callers use `poke()` when they need immediate delivery.

## Verification

Exercise refusal inside callbacks with and without a store, concurrent cycles, saves and restores,
reentry and exceptions, and a save and restore while `run()` is active. Run macOS tests and compare
the hot-path benchmark and invariants before and after; leave Linux checks to CI.
The engine-state tests also pass under macOS ThreadSanitizer, including concurrent RollingStats saves.

On the same Mac, one 200,000-cycle run before and after measured 290.5/291.2 ns (chain),
210.6/215.0 ns (idle queues), and 109.6/117.1 ns (ingest). These single runs include measurement
noise; the lock adds a cost to each cycle. Allocation, callback and checksum invariants are unchanged.
