# A tape header that does not compile the time-series nodes

**Status: in progress.** Closes [flywheel-dag#136](https://github.com/tomlin256/flywheel-dag/issues/136).

## Problem

The nightly asan job is cancelled at its 15 minute limit. It is not a hang: in both cancelled runs every test that ran passed in its
usual time, and the tests had 2 to 3 minutes left when the limit came. The Build step had grown from 8.5 to 12.5 minutes.

`TemporalTangentNode` (flywheel-dag#81) made `dag_aad.hpp` include `dag_timeseries.hpp`. GCC emits the vtable of a non-template inline
class, and every virtual function it names, wherever it parses the class's constructor, used or not. A unit that includes
`dag_aad.hpp` for a tape therefore compiles every time-series node, the state stores and the JSON code.

CPU seconds for one unit, GCC 15.2 on arm64, one compile at a time (0e88b6b is the last commit whose asan job passed):

| Unit | Mode | 0e88b6b | 808ce8e |
|---|---|---|---|
| `test_aad_dual.cpp` | asan | 6.3 | 26.3 |
| `test_aad_dual.cpp` | none | 2.4 | 9.4 |
| `test_dag_reduce_choice.cpp` | asan | 14.3 | 32.3 |
| `test_dag.cpp` (no `dag_aad.hpp`) | asan | 26.8 | 22.4 |
| `test_timeseries.cpp` (no `dag_aad.hpp`) | asan | 57.8 | 49.0 |

## The change

1. `dag_aad_tape.hpp`/`.inl` hold everything `dag_aad.hpp` held but `TemporalTangentNode`, and `dag_aad_temporal.hpp`/`.inl` hold that.
   `dag_aad.hpp` includes both, so no consumer's code changes. The code itself is moved, not edited.
2. The tests, their shared headers and the examples that use no `TemporalTangentNode` include `dag_aad_tape.hpp`.
3. `test_aad_dual.cpp` includes that header alone and holds, by `static_assert`, that it defines neither the time-series nodes nor
   `TemporalTangentNode`.
4. The asan job is measured with a dispatched run. The workflow says its limit is about twice a cold run, so the limit is set by that
   measurement, not ahead of it. A hung test is already named by the test preset's 120 s timeout.

Done when the build and tests pass locally and a dispatched Sanitizers run is green.

## Self-review

- A consumer that includes `dag_aad.hpp` keeps paying until it moves to `dag_aad_tape.hpp`; the header says so.
- `dag_aad.hpp` cannot drop `TemporalTangentNode`: v1.6.0 shipped it there.
- New headers need no install or test registration: both glob.
