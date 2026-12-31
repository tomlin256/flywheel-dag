# flywheel-dag

[![CI](https://github.com/tomlin256/flywheel-dag/actions/workflows/ci.yml/badge.svg)](https://github.com/tomlin256/flywheel-dag/actions/workflows/ci.yml) [![clang-tidy](https://github.com/tomlin256/flywheel-dag/actions/workflows/clang-tidy.yml/badge.svg)](https://github.com/tomlin256/flywheel-dag/actions/workflows/clang-tidy.yml) [![Sanitizers](https://github.com/tomlin256/flywheel-dag/actions/workflows/sanitizers.yml/badge.svg)](https://github.com/tomlin256/flywheel-dag/actions/workflows/sanitizers.yml)

A header-only C++23 reactive DAG computation engine.

Build a graph of typed nodes once, feed it values, and get a callback when an output changes.
Every node caches its value and recomputes only when something it depends on moved. Feed
threads post into thread-safe inputs; a single-threaded, event-driven engine drains them and
evaluates only the part of the graph they dirtied.

## Features

- **Typed nodes** — `ComputeNode<Out, Ins...>` over a functor, with cached values and pluggable
  equality policies that decide what counts as a change.
- **Per-node invalidation** — `Eager` (recompute whenever anything upstream fired) or `Lazy`
  (recompute only when an input's value actually changed).
- **Thread-safe sources** — `AsyncInput<T>` (latest value wins) and `AsyncQueue<T>` (every value,
  delivered as a per-cycle batch), drained by an `Engine` that sleeps until data arrives. Plain
  `Input<T>::set()` is not thread-safe: call it on the eval thread, not from a feed thread.
- **An allocation-free steady state** — value buffers are recycled, and `InPlaceComputeNode`
  covers outputs that own heap.
- **Incremental time-series nodes** (`dag::ts`) — rolling mean/stddev, EWMA, rolling min/max and
  sum, z-score, tick- and time-based delays, thresholds with hysteresis, debouncing and rate
  limiting.
- **Arithmetic and trigonometric op nodes** (`dag::ops`) — each op its own type, with
  closed-form partial derivatives.
- **Algorithmic differentiation** (`dag::aad`) — an output's derivative with respect to every
  input in one reverse sweep, or every output's derivative in one direction in one forward sweep,
  at the values the graph holds, through the ops, the time-series nodes at their current state,
  and compute nodes written as generic lambdas, which are differentiated with dual numbers. A tape
  can be kept and recorded again without allocating, and gradient and tangent nodes keep one to
  deliver sensitivities through the engine like any other output.
- **A subgraph as a function** (`dag::reduce`) — the nodes between some arguments and one output or
  several, as a function that a solver calls at any point, with a gradient or a Jacobian, without
  moving the graph and without allocating once warm. A `ReductionNode` binds it at each evaluation
  and runs the solver in the engine.
- **Snapshot and restore** of stateful nodes, discovered by walking the graph; a JSON file store
  writes atomically.
- **Deterministic replay** of recorded sessions through an unmodified graph, with no threads or
  timers.
- **Graphs across engines** (`dag::remote`) — a node of one engine as a source of another, in another
  thread or another process, with each engine keeping its own cycle. An edge crosses at a cycle
  boundary, a cycle's changes arrive together, and a peer that is not there is a value the graph
  reads, so one engine can start, stop and restart while the others run.
- **DOT/SVG export** of the graph, and composable modules for building it in pieces.

## Quick start

### Add it to a CMake project

```cmake
include(FetchContent)
FetchContent_Declare(flywheel_dag
  GIT_REPOSITORY https://github.com/tomlin256/flywheel-dag.git
  GIT_TAG        v1.8.0)
FetchContent_MakeAvailable(flywheel_dag)

target_link_libraries(my_app PRIVATE flywheel::dag)
```

The engine is C++23. Linking `flywheel::dag` asks CMake for `cxx_std_23`, so your target is compiled
as C++23 (a higher standard of your own is left alone), and a header included below C++23 stops the
build with one error. A build outside CMake must pass `-std=c++23` itself.

Adding the engine with `FetchContent` needs CMake 4.0 or later in your project too, because the engine's own
`CMakeLists.txt` asks for it. The installed package below asks for 3.20, which `cxx_std_23` needs, and no more.

The engine depends on [spdlog](https://github.com/gabime/spdlog) and
[nlohmann/json](https://github.com/nlohmann/json). It fetches them itself unless your project
already provides `spdlog::spdlog` and `nlohmann_json::nlohmann_json`. Its tests and examples build
only when flywheel-dag is the top-level project.

### Or install it and find it with `find_package`

From a checkout, configure and install. Nothing needs building first:

```bash
cmake --preset relwithdebinfo-macos-arm64        # relwithdebinfo-linux-arm64 or -linux-x86_64 on Linux
cmake --install build/relwithdebinfo-macos-arm64 --prefix /opt/flywheel-dag
```

The prefix holds the engine alone: its headers, a `find_package` config and the LICENSE file.
Configure your project with `-DCMAKE_PREFIX_PATH=/opt/flywheel-dag`, and find it:

```cmake
find_package(flywheel_dag 1 CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE flywheel::dag)
```

Your project provides spdlog and nlohmann/json, in one of two ways:

- **As installed packages.** The engine's config finds them with `find_package`.
- **Through your own FetchContent**, made available before `find_package(flywheel_dag)`. The
  config uses a `spdlog::spdlog` or `nlohmann_json::nlohmann_json` target that already exists,
  and looks for a package only when there is none, so your build holds one copy of each.

The engine is tested with spdlog 1.17.0 and nlohmann/json 3.12.0. A major release may break the
API, so `find_package(flywheel_dag 1)` accepts any 1.y.z release and nothing newer, and a request
for 0.3 is refused.

### A first graph

```cpp
#include <flywheel/dag.hpp>

using namespace dag;

auto a   = Input<double>::make("a", 2.0);
auto b   = Input<double>::make("b", 3.0);
auto sum = ComputeNode<double, double, double>::make(
    "sum", {a, b}, [](const double& x, const double& y) { return x + y; });

EvalContext ctx;
get_value<double>(sum->eval(ctx));   // 5
a->set(4.0);                         // marks sum dirty
get_value<double>(sum->eval(ctx));   // 7
```

### An engine with an async source

```cpp
#include <flywheel/dag_engine.hpp>
#include <flywheel/dag_timeseries.hpp>

using namespace dag;

async::Engine engine;

auto signal = async::AsyncInput<double>::make("signal", 0.0);
engine.addSource(signal);

auto z     = ts::ZScoreNode::make("signal.z", signal, 50);   // over a 50-sample window
auto alert = ts::ThresholdNode<double>::make("signal.alert", z, 3.0);

engine.addOutput<bool>(alert, [](const bool& on) { /* fires only when it changes */ });

// Any thread: signal->post(value);
engine.run();   // blocks; call engine.stop() from a callback or another thread
```

[`examples/quickstart.cpp`](examples/quickstart.cpp) builds a complete graph — a rolling z-score,
a threshold with hysteresis, a warm-up gate and a latched alert — and drives it deterministically
with `Engine::step()`:

```bash
cmake --preset relwithdebinfo-macos-arm64        # relwithdebinfo-linux-arm64 or -linux-x86_64 on Linux
cmake --build --preset relwithdebinfo-macos-arm64
./build/relwithdebinfo-macos-arm64/bin/quickstart
```

### Derivatives

`dag_aad_tape.hpp` takes derivatives over the graph, at the values it holds, in either direction:

```cpp
#include <flywheel/dag_aad_tape.hpp>
#include <flywheel/dag_ops.hpp>

using namespace dag;

auto x = Input<double>::make("x", 2.0);
auto y = Input<double>::make("y", 3.0);
auto f = ops::ProductNode<>::make("f", {x, ops::ExpNode<>::make("exp(y)", y)});   // x·eʸ

EvalContext ctx;
f->eval(ctx);                       // a pass reads evaluated values only

aad::adjoints(f, {x, y});           // reverse, one sweep: {eʸ, x·eʸ}
aad::tangents({f}, {{x, 1.0}});     // forward, one sweep: {eʸ}, the derivative along x
```

- The ops supply their partials in closed form. A `ComputeNode`'s lambda is opaque, so for a
  functor a pass can see into, use `aad::DifferentiableNode<N>`. Its functor is written once, as a
  generic lambda, and differentiated with dual numbers.
  [`examples/aad.cpp`](examples/aad.cpp) prices a call that way, and checks its sensitivities both
  ways against bumps. A node of your own joins a pass by overriding `NodeBase::partials()`, and no
  node is larger for it.
- A pass evaluates nothing, advances no stateful node, and never reads the branch a `ConditionNode`
  did not take. Its root must already be evaluated, so run it in the root's output callback, or
  after evaluating the root.
- A node with inputs but no partials is a barrier: every opaque `ComputeNode`, and a `dag::ts` node
  that does not take and give a double. A derivative through one throws `std::domain_error` rather
  than answer 0.
- The other `dag::ts` nodes give the derivative of their last update with respect to the sample it
  took, the state it started from held fixed: an EWMA's is its α. That is the latest sample's
  share, and does not count what earlier samples put into the state.
- `aad::TemporalTangentNode` (`dag_aad_temporal.hpp`) is the distinct API for forward sensitivities through successive
  samples. It tracks EWMANode, RollingStats, RollingSumNode, EWMATickRateNode, DeltaNode<double>,
  DelayNode<double>, ZScoreNode, OutlierGateNode and RateLimiterNode<double>, plus ordinary
  differentiable ops in the same chain (a `RollingStats` built with `Samples::Present` is not tracked: it is opaque,
  as a `ComputeNode` is). An opaque `ComputeNode` contribution raises
  `std::domain_error` when it reaches a root, including through retained samples;
  `ConditionNode` follows only its selected branch. Structured and discrete outputs are barriers.
  Create and evaluate it before the graph consumes its first sample, and make it the first pull of
  each sample: a source sample is tracked once, and graph inputs must remain stable throughout
  the sweep of all roots. Restoring node state resets temporal sensitivities; they are not
  persisted. Existing `Tape` and `TangentNode` retain their local-current-sample semantics.
- An output callback fires only when the output's value changes, and a gradient can change while
  the value does not: x·y is 6 at (2, 3) and at (3, 2). For an engine to deliver sensitivities,
  register an `aad::GradientNode`, whose value is the gradient:

  ```cpp
  auto grad = aad::GradientNode::make("grad", f, {x, y});
  engine.addOutput<std::vector<double>>(grad, [](const std::vector<double>& g) {
      // g[0] = ∂f/∂x, g[1] = ∂f/∂y
  });
  ```

  It recomputes whenever anything upstream of `f` fires, and records its tape again each time. The
  tape is kept, so once warm a recompute allocates nothing, and on the 17-node call of
  `examples/aad.cpp` it costs about three evaluations of the graph. Its forward-mode counterpart,
  `aad::TangentNode`, holds several roots' derivatives in one direction, from one tape and one
  sweep: `aad::TangentNode::make("along x", {f, g}, {{x, 1.0}})` holds ∂f/∂x and ∂g/∂x, for another
  root `g`.
- A pass of your own can keep its tape too. `Tape::record()` records the same roots again at the
  values the graph holds now, and `adjoints()` and `tangents()` each have a form that writes into
  a span. Once the tape has met the nodes a point reaches, a record and its sweeps allocate
  nothing:

  ```cpp
  aad::Tape tape({f});                  // f is clean
  const std::array<NodePtr, 2> wrt{x, y};
  std::array<double, 2> g{};
  tape.adjoints(f, wrt, g);             // {eʸ, x·eʸ}

  y->set(4.0);
  f->eval(ctx);
  tape.record();                        // the same root, at the new point
  tape.adjoints(f, wrt, g);
  ```

### A subgraph as a function

`dag_reduce.hpp` turns the nodes between some argument nodes and a root into a function of the arguments, so
that a solver can ask what an output would be, had an input been x, without setting the input:

```cpp
#include <flywheel/dag_reduce.hpp>

EvalContext ctx;
price->eval(ctx);                               // a reduction reads a clean root

dag::Reduction f = dag::reduce(price, {vol});   // price as a function of vol
f({0.30});                                      // the price, had vol been 0.30
double vega = 0.0;
f.gradient({0.30}, {&vega, 1});                 // the same, and ∂price/∂vol there

spot->set(101.0);                               // the point moves,
price->eval(ctx);
f.bind();                                       // so read it again
```

- A call moves nothing in the graph: no node is evaluated or invalidated, and no stateful node ticks. Once warm, a
  call, a gradient and a `bind()` allocate nothing. [`examples/reduce.cpp`](examples/reduce.cpp) finds an implied
  volatility this way, by Newton's method, and checks it against the graph.
- Everything no argument reaches is a constant, which `bind()` reads from the graph. A bound reduction describes one
  point: once a value it read moves, bind it again. `bind()` needs a clean root that holds a double and evaluates
  nothing, so bind in the root's output callback, in a node that has just pulled the root, or after evaluating it.
- A node that an argument moves is called through a step it gives the reduction. A reduction calls a functor only where
  a contract its author has already accepted makes that safe:

  | Node | Called |
  |---|---|
  | Every `dag::ops` node, and `ConditionNode` | Always |
  | `aad::DifferentiableNode`, `MemoizedComputeNode` | Always: the one's functor has no side effects, and the other's is a pure function |
  | `ComputeNode`, `InPlaceComputeNode`, `TweakableComputeNode` | When `Lazy`, which says that the functor is a pure function of its inputs |
  | `EWMANode`, `RollingStats`, `RollingSumNode`, `ZScoreNode`, `OutlierGateNode`, a `DelayNode` of no ticks | Always: the step applies the node's last update to another sample, and advances nothing |
  | A `DelayNode` of a tick or more, `EWMATickRateNode`, a `ZScoreNode` with no spread | Never, and not needed: none reads its sample, so each is a constant |
  | Every other `dag::ts` node, a `RollingStats` built with `Samples::Present`, an `Eager` compute node, any node that does not override `reduceStep()` | Never: a barrier |

  A barrier that an argument moves makes `bind()` throw `std::domain_error`, naming the argument and the node. A node
  of your own joins by overriding `NodeBase::reduceStep()`, and no node is larger for it.
- `bind()` follows the branch a `ConditionNode` took, and takes a tweaked node as a constant. A condition that an
  argument moves is followed where the branch the graph did not take is clean, since something else evaluated it
  at this point: a call then runs both branches and selects by the trial condition. Where that branch is stale,
  `bind()` throws `std::domain_error`, since a reduction evaluates nothing. A `ReductionNode` (below) that is given
  both branches as inputs evaluates them itself, and always binds.
- The gradient sweeps the ops' closed-form partials and a `DifferentiableNode`'s dual numbers in reverse, at the trial
  point. It asks only the steps it passes through, so never the node that computes a condition, nor a branch the
  call did not select. One of those with no partials, such as a `Lazy` `ComputeNode`, makes `gradient()` throw, and
  calls still work.
- A reduction of several roots is a function ℝⁿ → ℝᵐ, such as the residuals of a fit, and a node the roots share
  runs once per call:

  ```cpp
  dag::Reduction r = dag::reduce(std::vector<NodePtr>{r0, r1, r2}, {a, b});
  std::array<double, 3> y{};
  std::array<double, 6> j{};                      // by rows: j[2i + k] = ∂rᵢ/∂argₖ
  r({1.0, 2.0}, y);                               // every root's value, had (a, b) been (1, 2)
  r.jacobian({1.0, 2.0}, y, j);                   // the same, and the Jacobian there
  ```

  `jacobian()` asks each step once, and sweeps in reverse once per root, or forward once per argument where there
  are fewer arguments than roots. The one-root calls, `f(x)` and `gradient()`, throw `std::logic_error` on a
  reduction of several roots.
- In an engine, a solver is a `dag::ReductionNode`. Each time it recomputes, it pulls its roots and its other
  inputs, binds its reduction to the point they hold, and hands it to a functor that returns the node's value:

  ```cpp
  auto implied = dag::ReductionNode<double, double>::make("implied vol", price, {vol}, {quote},
      [](dag::Reduction& f, const double& target) {
          double v = f.argument(0), vega = 0.0;   // from the vol the graph holds
          for (int i = 0; i < 20; ++i) {
              const double miss = f.gradient({v}, {&vega, 1}) - target;
              if (std::abs(miss) < 1e-12) break;
              v -= miss / vega;
          }
          return v;
      });
  ```

  It is `Eager`, since the point can move while the roots stand still, and a throw from the bind or the functor
  leaves it dirty with its value as it was. `makeInPlace()` takes a functor that writes into an `Out` that owns
  heap, as `InPlaceComputeNode`'s does. [`examples/fit.cpp`](examples/fit.cpp) fits a line to three points that
  move this way, by Gauss–Newton on the Jacobian of three residuals, and checks each line against the closed form.

### Two engines

`dag_remote.hpp` wires a node of one engine to a source of another. Each engine names the link and
declares its edges; neither sees the other's graph:

```cpp
#include <flywheel/dag_engine.hpp>
#include <flywheel/dag_remote.hpp>

using namespace dag;

auto transport = remote::InProcessTransport::make();           // joins engines in one process

// The worker's process: it reads a rate and reports a load.
async::Engine worker;
auto workerEnd    = remote::Endpoint::make("worker", transport);
auto toController = workerEnd->link("worker-1");
auto rate = toController->input<double>("rate", 0.0);          // 0 while no controller is attached
auto load = ComputeNode<double, double>::make("load", {rate}, [](double r) { return 3.0 * r; });
toController->output<double>("load", load);
worker.install(workerEnd);                                     // declare every edge before this

// The controller's process: it sets the rate and reads the load.
async::Engine controller;
auto controllerEnd = remote::Endpoint::make("controller", transport);
auto toWorker      = controllerEnd->link("worker-1");
toWorker->output<double>("rate", controller.makeInput<double>("rate", 2.0));
auto workerLoad = toWorker->optionalInput<double>("load");     // nullopt while no worker is attached
auto status     = toWorker->statusNode();                      // Absent, Attached or Refused
controller.install(controllerEnd);
```

- **An edge is a cycle boundary.** What one engine's cycle published, the other reads in its next
  cycle, and never part of it: a cycle's changes travel as one frame. A loop through two engines is
  one cycle of each, not a cycle in a graph.
- **Latest value or every value, as the reader declares.** `input<T>()` holds the peer's latest
  value, and a slow reader skips the ones between. `queue<T>()` delivers every value as a per-cycle
  batch, up to a bound, and then drops the oldest and counts it, or detaches, as declared.
- **Nobody there is a value.** While a link is not attached an input holds the value its
  declaration gave, a stateful node below takes that as a sample, and the link's status node says
  why. At each attach the sender sends everything the reader imports, so a restarted process
  starts from its peers' current state. A peer whose declarations do not match is refused, and
  both ends say which edge and why.
- **Types cross by name.** Arithmetic types, `std::string`, `std::vector` and `std::optional` are
  built in; a type with `to_json`/`from_json` crosses as CBOR once it is given a name; and
  `WireType<T>` writes any other.
- **The transport is an interface.** `ITransport` carries whole messages, in order, and says when
  the other end comes and goes. The engine ships two: `InProcessTransport`, which joins engines in
  one process, on one thread or several, and is what the tests step, and `LocalSocketTransport`,
  which joins processes on one host (below). A transport between hosts implements the same
  interface.
- **One process replays alone.** A link hands each cycle's arrivals to a tap, and `LinkReplay` plays
  the recording back into the same graph with no peer, beside `dag_replay.hpp`'s sources.

[`examples/two_engines.cpp`](examples/two_engines.cpp) runs both engines above on one thread, takes the worker
away and brings it back, and prints what the controller reads at each step.

### Two processes

The same two engines in two processes on one host differ in one line each, the transport.
`dag_remote_local_socket.hpp` carries a link over a Unix domain socket:

```cpp
#include <flywheel/dag_remote_local_socket.hpp>

remote::LocalSocketOptions options;
options.retryInterval = std::chrono::milliseconds(100);   // how often an end that is down tries again
options.stallTimeout  = std::chrono::seconds(2);          // how long a peer may leave bytes unread

auto transport = remote::LocalSocketTransport::listen("/run/app/links.sock", options);    // the controller
auto transport = remote::LocalSocketTransport::connect("/run/app/links.sock", options);   // each worker
```

- **One path, one listener, any number of connectors**, and one connection for each link, so a
  slow peer on one link holds up no other. Either side may start first, and an end that is down
  tries again every `retryInterval`.
- **Both options are required**, and have no default: how soon a peer counts as gone is the
  application's to say. `stallTimeout` takes `LocalSocketOptions::never`. A closed or killed peer
  is seen at once; `stallTimeout` is for one that is alive and has stopped reading.
- **`send()` never blocks a cycle.** A frame is one `sendmsg()` on the engine's thread; when the
  socket is full the link's outbox conflates, as it does in process.
- **A thread of its own delivers**, or with `options.drive = Drive::Caller` none does and the
  program calls `step()`, which is how the tests drive two engines over a real socket with no wait
  and no clock.
- **The listener owns the path** through a lock file beside it: a second listener throws, and a
  socket file left by a process that has gone is replaced. Whoever may open the path may attach,
  so its directory's permissions are the application's.
- POSIX only: the header declares nothing where `<sys/un.h>` does not exist, and
  `FLYWHEEL_DAG_HAS_LOCAL_SOCKET` says whether the transport is there.

[`examples/two_processes.cpp`](examples/two_processes.cpp) is the controller and the worker as two
processes: run with no argument it listens, starts itself again as the worker, and prints the load
of each rate it sets.

## Concepts

- **Build nodes with `make()`**, never a constructor: `make()` wires the node into the graph once
  it is owned by a `shared_ptr`.
- **Change is a policy.** Each node compares its new value with its cached one through an
  equality policy — `TypedEqualityPolicy<T>` (the default, `operator==`), `EpsilonPolicy<T>`,
  `AlwaysChangedPolicy` or `PredicateEqualityPolicy`. Only a change notifies downstream.
- **Eager or Lazy, per node.** An `Eager` node recomputes whenever anything upstream fired — the
  right answer for any node whose output is not a pure function of its inputs' values, such as
  every stateful time-series node. A `Lazy` node recomputes only when an input's value changed.
  A `ConditionNode` passes on only what its condition and the branch it took say, so a move of
  the other branch reaches none of its consumers.
- **Sources and the engine.** Feed threads `post()` into async sources. On each wake the engine
  flushes every source, evaluates the dirty outputs, and fires a callback only when an output's
  value changed.
- **State.** Stateful nodes implement `IStatefulNode`. `Engine::saveState()` and
  `restoreState()` find them by walking up from the registered outputs, so nothing needs
  registering twice.
- **Replay.** `ReplayCoordinator`, `ReplayClock`, `ReplayInput<T>` and `ReplayQueue<T>` play a
  recorded session through the same graph the live sources feed.

## Headers

All headers live under `include/flywheel/`; include the `.hpp`, never the `.inl`. Each `.hpp` compiles as the only
include of a unit, so none needs another to come first (`test_headers_alone`).

| Header | Namespace | Provides |
|---|---|---|
| `dag.hpp` | `dag` | `Input`, `ComputeNode`, `InPlaceComputeNode`, `TweakableComputeNode`, `ConditionNode`, `Graph`, equality policies, `NodeBase`, `aad::IDifferentiable`, `IReduceStep` |
| `dag_async.hpp` | `dag::async` | `AsyncInput`, `AsyncQueue`, `FeedRegistry`, `TickLoop` |
| `dag_engine.hpp` | `dag::async` | `Engine`, `CycleSeqLock` |
| `dag_compute_module.hpp` | `dag::async` | `IComputeModule` — self-contained subgraphs |
| `dag_timeseries.hpp` | `dag::ts` | `RollingStats` (over every sample, or with `Samples::Present` over the ones an optional upstream holds), `RollingSumNode`, `RollingMinMaxNode`, `EWMANode`, `EWMATickRateNode`, `DeltaNode`, `DelayNode`, `makeTimeDelayNode`, `ThresholdNode`, `ZScoreNode`, `OutlierGateNode`, `RateLimiterNode`, `DebounceCountNode`, `LatchedDebounceNode`, `WindowNode` |
| `dag_ops.hpp` | `dag::ops` | `SumNode`, `ProductNode`, `DiffNode`, `DivideNode`, `NegateNode`, `ExpNode`, `LnNode`, `PowerNode`, `SqrtNode`, `SinNode`, `CosNode`, `TanNode`, `AsinNode`, `AcosNode`, `AtanNode`, `Atan2Node`, `Derivative` |
| `dag_aad_tape.hpp` | `dag::aad` | `Tape`, `adjoints`, `tangents`, `DifferentiableNode`, `Dual`, `GradientNode`, `TangentNode` |
| `dag_aad_temporal.hpp` | `dag::aad` | `TemporalTangentNode`; includes `dag_timeseries.hpp` |
| `dag_aad.hpp` | `dag::aad` | Both of the above. A unit that needs no `TemporalTangentNode` compiles much faster with `dag_aad_tape.hpp` |
| `dag_reduce.hpp` | `dag` | `reduce`, `Reduction`, `ReductionNode` — a subgraph as a function, with a gradient or a Jacobian, and a node that solves on it |
| `dag_state_store.hpp` | `dag` | `IStatefulNode`, `IStateStore`, `InMemoryStateStore`, `JsonFileStateStore` |
| `dag_memoize.hpp` | `dag` | `MemoizedComputeNode` |
| `dag_replay.hpp` | `dag::async` | `ReplayCoordinator`, `ReplayClock`, `ReplayInput`, `ReplayQueue` |
| `dag_remote.hpp` | `dag::remote` | `Endpoint`, `Link`, `RemoteInput`, `RemoteQueue`, `LinkStatus`, `LinkReplay` — one engine's nodes as another engine's sources; includes the two below |
| `dag_remote_transport.hpp` | `dag::remote` | `ITransport`, `IChannel`, `IChannelHandler`, and `InProcessTransport` for engines in one process |
| `dag_remote_local_socket.hpp` | `dag::remote` | `LocalSocketTransport`, `LocalSocketOptions` — a transport over a Unix domain socket, for engines in processes on one host (`FLYWHEEL_DAG_HAS_LOCAL_SOCKET` says whether it exists). Not included by `dag_remote.hpp` |
| `dag_remote_wire.hpp` | `dag::remote` | `WireType`, `WireWriter`, `WireReader`, `WireError` — how a value crosses, and how a type of your own is given a name and bytes |
| `dag_traversal.hpp` | `dag::traversal` | `bfs_upstream`, `BfsRange` |
| `dag_graph.hpp` | `dag` | `GraphExporter` — DOT, and SVG through Graphviz's `dot` on a POSIX host (`toSvg()`, and `dotPathFor()`, the `.dot` file it keeps when it fails; `FLYWHEEL_DAG_HAS_TO_SVG` says whether they exist). An edge to another engine is drawn as a stub that both ends name alike |
| `dag_window_status.hpp` | `dag::ts` | `WindowStatus`, `IWindowed` |
| `dag_ring_buffer.hpp` | `dag` | `RingBuffer` |
| `dag_thread_fence.hpp` | `dag` | `threadFence<Order>()` — `std::atomic_thread_fence` for a program built under `-fsanitize=thread` with `-Werror` on GCC; use it for a fence that orders atomics only |

## Building and testing

Requires a C++23 compiler and CMake 4.0 or later. CI builds and tests on Linux (GCC) and macOS
(Apple Clang). Clang before 19 with libstdc++ is not a supported build: Clang leaves sized
deallocation off until 19, so libstdc++'s `<new>` does not declare the sized `operator delete` that
`tests/test_allocation_counter.cpp` calls, and that test does not compile
([flywheel-dag#58](https://github.com/tomlin256/flywheel-dag/issues/58)).

A build tree belongs to one OS and one architecture, so a checkout that is built natively on a Mac and
in a Linux container needs a tree for each. The trees are named `build/<kind>-<os>-<arch>`.
`CMakePresets.json` spells out the fifteen in use, and `cmake --list-presets` shows the ones for your host:

```bash
cmake --preset relwithdebinfo-macos-arm64        # relwithdebinfo-linux-arm64 or -linux-x86_64 on Linux
cmake --build --preset relwithdebinfo-macos-arm64
ctest --preset relwithdebinfo-macos-arm64
```

The kind says how the tree is built, and is a CMake build type in lower case or a sanitizer:

| Kind | Build type | Compiled with | |
|---|---|---|---|
| `relwithdebinfo` | `RelWithDebInfo` | `-O2 -g -DNDEBUG` | The project's default, and what CI builds. `assert()` never runs. |
| `release` | `Release` | `-O3 -DNDEBUG` | |
| `debug` | `Debug` | `-g`, no optimisation | `assert()` runs. |
| `asan` | `RelWithDebInfo` | `-O2 -g -DNDEBUG`, `-fsanitize=address,undefined` | AddressSanitizer and UBSan: `FLYWHEEL_DAG_SANITIZE=asan`. |
| `tsan` | `RelWithDebInfo` | `-O2 -g -DNDEBUG`, `-fsanitize=thread` | ThreadSanitizer: `FLYWHEEL_DAG_SANITIZE=tsan`. |

The OS is `macos` or `linux`, and the architecture is `arm64` or `x86_64` (`aarch64` is spelled
`arm64`, `amd64` is spelled `x86_64`), so a Linux container on an Apple Silicon Mac builds
`linux-arm64`. A tree cannot be shared between platforms: it records the absolute path of its source,
the compiler and the target. CMake itself stops with "The current CMakeCache.txt directory … is
different than the directory …" when two platforms see the checkout at different paths, as a Mac and a
container do. It cannot see a name that lies, or two platforms at one path, so the top-level
`CMakeLists.txt` refuses both. A directory whose name claims a platform (`release-linux-arm64`,
`linux-x86_64`, `release-macos-arm64-clang`) must be `[<kind>-]<os>-<arch>` for the host, with anything
after the architecture free, and every tree remembers the platform of its first configure and refuses a
configure from another. A kind of `asan` or `tsan` also claims a sanitizer: the tree must be configured
with `-DFLYWHEEL_DAG_SANITIZE=asan` (or `tsan`) to match, since a tree that is named for a sanitizer and
is not built with it runs its tests uninstrumented and passes. Other names (`build`, `scratch`) claim
nothing and are yours.

The presets set the tree, the build type and a sanitizer kind's mode, and nothing else. CI also passes
`-Werror=author -Werror=deprecated`, and so does a strict local configure:

```bash
cmake --preset relwithdebinfo-macos-arm64 -Werror=author -Werror=deprecated
```

CI runs the Linux x86-64 suite both with GCC's default target and with `-march=x86-64`, the baseline target.
The Linux CI and sanitizer jobs print GCC's effective `-march`; the sanitizer jobs use the default target.

`-Werror=author` makes a CMake author warning an error. It is CMake 4.4's name for what earlier releases call `dev`,
and a CMake before 4.4 ignores it without a word, so a strict configure wants CMake 4.4 or later.
`-Werror=deprecated` makes deprecations errors on any CMake.

CMake 4.5 adds `non-target-directive`, a diagnostic that is off by default and sits in the new `strict` group under
`author`, so `-Werror=author` makes it an error. It reports `add_compile_definitions`, `add_compile_options`,
`add_definitions`, `add_link_options`, `include_directories`, `link_directories` and `link_libraries`. The project's own
options therefore go to targets: `build_tools_add_target_options` gives the warning flags and the sanitizer options to
the targets of a finished tree, and `test_non_target_directives` fails on a call of any of the seven commands in a CMake
file of the checkout, on every CMake. A new CMake file uses a target command, or that function. googletest makes two such calls and is not ours to change, so on CMake 4.5 or later the
top-level configure reports the category for what it fetches as a warning, and for this project's own files as an
error; `test_strict_configure` holds both. A project that pulls the engine in gets no such demotion.

That function and the check run by `test_non_target_directives` come from
[build-tools](https://github.com/tomlin256/build-tools): `cmake/shared/` is a copy of it at the tag that
`cmake/shared/MANIFEST` names. The copy is never edited in place. A fix is made and
released there, and reaches this project when the copy is written again from a checkout of build-tools:

```bash
cmake -DTAG=vX.Y.Z -DDEST=<flywheel-dag>/cmake/shared -P <build-tools>/tools/vendor.cmake
```

followed by the full build and tests, and one commit, `build: take build-tools vX.Y.Z`, with the release's notes in its
body. `test_build_tools_copy` holds the copy to its `MANIFEST`, and CI holds it to the tag.

`FLYWHEEL_DAG_BUILD_TESTS`, `FLYWHEEL_DAG_BUILD_EXAMPLES`, `FLYWHEEL_DAG_BUILD_BENCHMARKS` and
`FLYWHEEL_DAG_INSTALL` are on when flywheel-dag is the top-level project and off when it is a
subproject. A project that pulls the engine in as a subproject, and wants it in its own install,
sets `FLYWHEEL_DAG_INSTALL` itself.

ctest also installs the engine into a prefix under the build directory. It then builds a small
consumer against that prefix with `find_package` twice. The first build finds spdlog and
nlohmann/json as installed packages, and the second fetches the consumer's own copies. The
consumer searches only the prefixes it is given, so a package already installed on the machine
cannot stand in for one of them.

The tests, the example and the benchmark compile the engine's headers with `-Wall -Wextra
-Wpedantic` on GCC and Clang, and with `-Werror`, so any warning fails the build, on your machine
as in CI. `-DFLYWHEEL_DAG_WARNINGS_AS_ERRORS=OFF` relaxes a tree whose compiler has a warning that the
code does not answer yet, and each configure of such a tree says "warnings are not errors in this
tree". The option is cached, so a tree made with it off stays relaxed until
`cmake --preset relwithdebinfo-macos-arm64 -UFLYWHEEL_DAG_WARNINGS_AS_ERRORS` returns it to the default.
None of these flags reaches a consumer or a dependency. They are set only when flywheel-dag is the
top-level project, and never on `flywheel::dag`.

### clang-tidy

A workflow of its own, `clang-tidy.yml`, runs clang-tidy over the tests, the examples and the benchmark, and so over
every engine header they include, with the checks in `.clang-tidy`. It runs for a push or a pull request that changes more
than documentation, and on demand (`gh workflow run clang-tidy.yml --ref main`). The tool is LLVM 23 on both runners, and a
test, `clang_tidy_version`, fails on any other major. The tests are off until a configure names the tool:

```bash
cmake --preset relwithdebinfo-macos-arm64 -DFLYWHEEL_DAG_CLANG_TIDY=clang-tidy
ctest --preset relwithdebinfo-macos-arm64 -R '^clang_tidy_' -j8
```

Add `-DFLYWHEEL_DAG_INCLUDE_CLEANER=clang-include-cleaner` to configure the include-cleaner tests as well.
They check every public header and its paired `.inl` for direct standard includes, treating the pair's includes as a
union. The canary tests missing includes in both files. The check ignores project and dependency suggestions and a
few platform-specific false positives; the headers-alone checks remain necessary for dependent template names.
CI runs both tools at LLVM 23. On Ubuntu, `clang-include-cleaner-23` comes from `clang-tools-23`.

`FLYWHEEL_DAG_CLANG_TIDY` is a command on `PATH` or a path to one, and empty is the only value that leaves the tests
out: a configure that names a tool it cannot run, `OFF`, a true value such as `ON`, or a tool under a generator that
writes no compile database of one configuration (Ninja Multi-Config, Xcode) fails. `FLYWHEEL_DAG_CLANG_TIDY_ARGS` adds
arguments, as a list. Every run reads the root's `.clang-tidy`. There is one test per unit, a unit being a C++ source
that a target of the project compiles, so a switched-off example or benchmark has no test, and a unit's test is named by
its path: `clang_tidy_tests_<stem>`, `clang_tidy_examples_<stem>` and `clang_tidy_benchmarks_<stem>`
(`tests/test_dag.cpp` is `clang_tidy_tests_test_dag`). The gate is build-tools' module,
`cmake/shared/modules/build_tools_clang_tidy.cmake`, whose header has the rules; beside the units it registers
`clang_tidy_units`, which holds the list to the tree's `compile_commands.json` and names a file that is built and not
checked, or the reverse, `clang_tidy_version`, `clang_tidy_checks`, and three canaries that prove the gate bites:
`clang_tidy_canary_source`, `clang_tidy_canary_own_header` and `clang_tidy_canary_dependency_header`. The canaries are laid
out under the tree, and the header filter admits a header below any directory called `tests`, `examples` or
`benchmarks`, so a tree below one of those fails `clang_tidy_canary_own_header`: keep the trees in `build/`.
`clang_tidy_headers_alone`, the project's own, runs the tool over each public header as the only include of a unit, with
a unit's arguments and its flags after `--`: on a Mac that compiles the header against LLVM's own libc++, which keeps its
headers apart, so a header that uses a name of the standard library and does not include its header fails there, where a
build with the SDK's library passes. A dependency's sources are not units, so keep a local clone of one outside the
checkout or under a directory called `_deps`. A `.cpp` in `tests/`, `examples/` or `benchmarks/` that no target
compiles fails `test_clang_tidy_wiring`, and `test_clang_tidy_config` holds `.clang-tidy` and `.clangd` to what the gate
needs; neither needs clang-tidy. On a Mac, `brew install llvm` has LLVM 23; it is keg-only, so link its `clang-tidy` and
`clangd` into a directory on your `PATH`. On Ubuntu, `clang-tidy-23` is in LLVM's own apt repository, apt.llvm.org, and
`.github/workflows/clang-tidy.yml` shows the install.

### Sanitizers

A workflow of its own, `sanitizers.yml`, builds the tests with a sanitizer on Linux x86_64 and runs the whole suite. `asan` is
AddressSanitizer with UndefinedBehaviorSanitizer (and LeakSanitizer, which is part of its runtime on Linux), and `tsan` is
ThreadSanitizer. Both jobs run every night, and either one or both run on demand (`gh workflow run sanitizers.yml --ref main
-f which=both`, or `which=asan`, or `which=tsan`). The option is `FLYWHEEL_DAG_SANITIZE` (`OFF`, `asan` or `tsan`), set by the
presets `asan-*` and `tsan-*`, and it reaches the fetched dependencies too: a dependency built without it links into an
instrumented test with no error, and under ThreadSanitizer reads as a race in the project.

```bash
cmake --preset asan-macos-arm64        # tsan-macos-arm64 for ThreadSanitizer; -linux-arm64 or -linux-x86_64 on Linux
cmake --build --preset asan-macos-arm64
ctest --preset asan-macos-arm64
```

A sanitizer tree proves that its options took effect. The canaries `sanitizer_canary_asan`, `sanitizer_canary_ubsan` and
`sanitizer_canary_tsan` each commit one deliberate violation and need both a non-zero exit and the sanitizer's own report, and on
Linux `sanitizer_canary_lsan` does the same for a leak, so a tree whose options never took effect, or whose leak detector is off
(`ASAN_OPTIONS=detect_leaks=0`), fails them while every other test passes. `test_sanitizer_coverage` reads the tree's
`compile_commands.json` and link lines and names any unit or executable, a dependency's included, that lacks the mode's options.
UBSan stops the program at its first finding (`-fno-sanitize-recover=undefined`). The workflow sets
`ASAN_OPTIONS=detect_stack_use_after_return=1:strict_string_checks=1:detect_leaks=1`, `UBSAN_OPTIONS=print_stacktrace=1` and
`TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`, and `ctest` is the whole suite: no test is selected out, and
`test_ci_sanitizers` holds the workflow to that. LeakSanitizer exists only on Linux (Apple's runtime answers "detect_leaks is not
supported on this platform"), so a run on a Mac leaves `detect_leaks` out.

## Benchmark

The separate `bench_temporal_chain` target reports time per sample for temporal tangents
through 128 and 256 negations. Build and run it like `bench_hot_path` below, without arguments.

[`benchmarks/bench_hot_path.cpp`](benchmarks/bench_hot_path.cpp) measures what one engine cycle
costs on six generic workloads, two of them as more than one row:

| Row | Workload |
|---|---|
| `chain` | An `AsyncInput<double>` feeding 11 compute and time-series nodes, with 4 registered outputs |
| `idle-queues` | 32 `AsyncQueue`s, stepped with nothing posted |
| `ingest` | A heap-owning value, with one `post()` and one `flush()` per cycle |
| `solve` | A node that binds a reduction of x·x − a over x, and takes six Newton steps on it, each cycle |
| `ops-compute`, `ops-moving`, `ops-held` | Eight capped multiples of a signal, a `SumNode` that folds them, its `SqrtNode`, and a `DiffNode` of the two. The first row folds with a `ComputeNode` instead, and in the last the signal is above the cap, so the multiples stand still |
| `gradient`, `tangent` | A derivative pass on every cycle, through an `EWMANode`, a `DifferentiableNode` and an n-ary product: a `GradientNode` of the root over its two sources, and a `TangentNode` of two roots along one source |

The three `ops` rows are one graph, so their differences mean something where a row alone does not.
`ops-moving` less `ops-compute` is what the shape of an n-ary op node costs or saves: a
floating-point sum folds as it pulls, even if it then skips. `ops-moving` less `ops-held` is what a skip saves:
in `ops-held` each multiple recomputes to the value it already publishes, and the three op nodes
below pull their inputs and do nothing.

It is built on demand and is not a ctest test:

```bash
cmake --build --preset relwithdebinfo-macos-arm64 --target bench_hot_path
./build/relwithdebinfo-macos-arm64/bin/bench_hot_path                # 200000 measured cycles per row
./build/relwithdebinfo-macos-arm64/bin/bench_hot_path --invariants   # the exact columns only
./build/relwithdebinfo-macos-arm64/bin/bench_hot_path --queue-arrivals  # also time an arriving queue
```

On Linux it is `relwithdebinfo-linux-arm64` or `relwithdebinfo-linux-x86_64`, the tree CI builds.

`ns/cycle` depends on the machine and its load, so compare it only with another run on the same
machine. The other columns are exact, and the same on every platform:

- `allocs/cycle` counts calls to any of the global allocation functions, and is 0 in every row;
- `callbacks` counts the output callbacks that fired;
- `checksum` is the sum of the values they received.

The opt-in `queue-arrivals` row posts one value to an `AsyncQueue<double>` on every cycle.
It allocates batches, and its allocation count can differ between standard libraries; it is
therefore excluded from `--invariants`.

CI prints the timings and fails if `--invariants` differs from
[`benchmarks/expected_invariants.txt`](benchmarks/expected_invariants.txt). A test,
`test_bench_invariants`, holds that file to what is true of the rows however they are computed: no
row allocates, `idle-queues` and `ops-held` deliver nothing, and `ops-compute` and `ops-moving`
deliver the same.

[`benchmarks/bench_remote.cpp`](benchmarks/bench_remote.cpp) is a program of its own, built and run the same way
(`--target bench_remote`), with the same columns. It measures what a link to another engine costs a cycle:

| Row | Workload |
|---|---|
| `no-link` | An `AsyncInput<double>` feeding three compute and time-series nodes, in an engine with no link |
| `idle-link` | The same chain in an engine that also has an attached link, which carries nothing |
| `loopback` | Two engines on an in-process transport that send each other one `double` every cycle |
| `socket` | The same two engines and the same drive on a local socket, both ends in this process and stepped by hand |
| `two-process` | The far engine in a process of its own, which the benchmark starts: a cycle is one round trip, and each engine waits in `run()` for the other |

`idle-link` less `no-link` is what a quiet link costs each cycle, and `socket` less `loopback` is what the socket
costs with no scheduler in the figure. `two-process` is mostly the scheduler: four wake-ups a round trip. CI fails if
its `--invariants` differs from
[`benchmarks/expected_remote_invariants.txt`](benchmarks/expected_remote_invariants.txt), and
`test_bench_remote_invariants` and `test_bench_remote_invariants_socket` hold that file: no row allocates, `no-link`
and `idle-link` deliver the same, and so do `loopback` and `socket`.

## Documentation

The engine's contract is written beside the code, in the comment blocks of its headers: the
invalidation protocol and what an equality policy can and cannot gate in `dag.hpp`, the rules for
flushing and allocation in `dag_async.hpp`, the cycle in `dag_engine.hpp`, state persistence in
`dag_state_store.hpp`, what a reduction may call in `dag_reduce.hpp`, and what crosses between engines, when, and
what a graph reads while a peer is away in `dag_remote.hpp`. [`docs/plans/`](docs/plans) has the reasoning behind each fix.
[`CLAUDE.md`](CLAUDE.md) is the short list of rules a contributor or coding agent needs before
touching any of it, and [`docs/engine_rules.md`](docs/engine_rules.md) holds the rules for code that
builds nodes and drives an engine.

## License

MIT — see [`LICENSE`](LICENSE).
