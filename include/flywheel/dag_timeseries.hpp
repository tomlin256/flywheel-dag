// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_timeseries.hpp — time-series processing nodes built on dag.hpp
//
// Design principles
// ─────────────────
//  • Each node keeps only the state its incremental update needs.
//  • Evaluation is pull-based: a node nothing pulls never computes.
//  • Each node takes an IEqualityPolicy for its output; see IEqualityPolicy
//    (dag.hpp) for what that gates.
//  • make() throws std::invalid_argument, naming the node, for an argument that
//    cannot work: an alpha outside (0, 1]; a window of 0 for RollingStats,
//    RollingSumNode, ZScoreNode and OutlierGateNode; and a window of SIZE_MAX
//    for those four and RollingMinMaxNode, and a delay of SIZE_MAX for
//    DelayNode. Each of those six sizes a ring buffer, its own or its
//    RollingStats', at one more than the window, a size that wraps to 0 for
//    SIZE_MAX. A smaller window too large to hold throws from make() what the
//    allocation of the node's storage throws, std::length_error or
//    std::bad_alloc.
//  • RollingMinMaxNode, WindowNode and DelayNode accept a window of 0, and a
//    delay of 0 passes each sample through. WindowNode accepts SIZE_MAX as
//    well: its std::deque keeps no spare slot, and the window never fills.
//  • RollingStats, RollingSumNode, DelayNode and WindowNode reject a snapshot
//    with more samples than their window: restoreState() throws std::runtime_error,
//    naming the node, before changing it. RollingMinMaxNode keeps only the
//    candidates its own window would retain. When the window grows, the node
//    fills on from the samples the snapshot covers. A delay is not warm while
//    it is still returning its initial value instead of a delayed sample.
//  • A missing, mistyped or rejected state key throws std::runtime_error naming
//    the node, without changing its state. Integral sample bounds, min/max
//    deque ticks and the rolling stats count are checked before restore. An
//    older snapshot may lack a key saved beside the state (StatefulNodeBase);
//    a snapshot cannot hold both a saved value and `standIn` true.
//    A bag that does not promise every key may lack values saved beside the
//    state: the node then uses the stand-in described at its declaration.
//    A snapshot cannot specify both a stand-in and the value it replaces.
//
// Node catalogue
// ──────────────
//  WindowNode<T>       — keeps the last N values as a std::deque<T>
//  RollingStats        — mean + stddev of the last N values, from them alone
//                        exposes mean(), stddev(), variance() directly;
//                        with Samples::Present, of the last N values an
//                        optional upstream held
//  RollingSumNode      — sum of the last N values, from them alone
//  RollingMinMaxNode   — sliding min/max via monotonic deque, O(1) amort.
//                        output: std::pair<double,double> {min, max}
//  EWMANode            — exponential weighted moving average (alpha)
//  EWMATickRateNode    — EWMA-smoothed tick occurrence rate (alpha)
//  DeltaNode<T>        — first difference (value − previous)
//  DelayNode<T>        — N-tick ring buffer; output is value from N ticks ago
//  makeTimeDelayNode<T> — time-based delay: the value as of now − horizonUs
//  ThresholdNode<T>    — bool: level detector, optional hysteresis
//  ZScoreNode          — (x − μ) / σ  using a RollingStats internally
//  OutlierGateNode     — passes raw value if |z| < threshold, else mean
//  RateLimiterNode<T>  — holds its last emitted value while |Δ| < minDelta
//  DebounceCountNode       — bool: only true after N consecutive true ticks
//  LatchedDebounceNode     — std::optional<bool>: edge-triggered onset/resolved with debounce
//
// Derivatives
// ───────────
// A node that takes a double and gives one says how its value moves with the
// sample it took (NodeBase::partials()): the derivative of its last update
// with respect to that sample, with the state the update started from held
// fixed. So a tape (dag_aad_tape.hpp) differentiates through the node at the state
// it holds, and an EWMA's partial is its α. That answers "had the latest
// sample been higher, how much would the value move?". It does not count what
// an input's earlier samples put into the state, so for an input that fed
// them too it is the latest sample's share (flywheel-dag#81).
//
// A node whose value does not depend on its latest sample names no input, and
// is a constant to a pass: a restored value until the next sample, a delay
// of a tick or more, a tick rate, a z-score with no spread to measure against,
// a first difference's first update, and a rate limiter that held its sample
// back. A node that does not take and give
// a double gives no partials, and is a barrier: WindowNode, RollingMinMaxNode,
// ThresholdNode, the two debounce nodes, a RollingStats built with
// Samples::Present (it takes a std::optional<double>), and the templates at any
// type but double. makeTimeDelayNode builds an Eager ComputeNode, a barrier too.
//
// Reductions
// ──────────
// Six nodes give a dag::Reduction (dag_reduce.hpp) a step, which applies the
// node's last update to another sample: EWMANode, RollingStats,
// RollingSumNode, ZScoreNode, OutlierGateNode, and a DelayNode of no ticks,
// which passes its sample through at any type. A step reads what it needs of
// the node at bind() (IReduceStep::bind()), so it answers for the point it was
// bound at until the next bind(), however the node moves on, and a call
// advances nothing. The average's, the mean's and the sum's steps, and the
// gate's where it replaces a sample by the mean, work from the value the node
// holds and the sample its update took: to the bit at that sample, and at
// another to within the rounding of the numbers on the way, so not finite at
// any sample while the value the node holds is not. The z-score's step, and
// the gate's where a sample passes, are the update itself.
//
// A node that reads no sample at this point is a constant to a reduction, as
// it is to a pass: a restored value until the next sample, a delay of a tick
// or more, a tick rate, and a z-score with no spread. Every other node gives
// no step, and is a barrier: DeltaNode and RateLimiterNode, whose state keeps
// nothing their last update started from,
// WindowNode, RollingMinMaxNode, ThresholdNode, the two debounce nodes, and a
// RollingStats built with Samples::Present.

#include "dag.hpp"
#include "dag_ring_buffer.hpp"
#include "dag_state_store.hpp"
#include "dag_window_status.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <deque>
#include <format>
#include <optional>
#include <span>
#include <cmath>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace dag::ts {

namespace detail {
// The double an integral maximum rounds to restores as that maximum in a legacy snapshot.
template<typename T> T fromSnapshot(double value);

enum class RestoreKept : std::uint8_t { None, Value, StandIn, NoSample };

// A first half leaves any earlier phase in place. Ordinary is an untouched
// evaluation path; New takes the next input as a first sample. Published holds
// a restored value until an input fires; Watching also holds it, but must ask
// its sources because the dirty input stopped their invalidations.
struct RestoreTrack {
    enum class Phase : std::uint8_t { Ordinary, New, Published, Watching };
    Phase phase = Phase::Ordinary;
    bool waiting = false;
    bool restored = false;
    // Independent of the engine's restored mark: save the snapshot's keys
    // until publication (including finding no value) or a real sample.
    bool unfinished = false;
    RestoreKept kept = RestoreKept::None;
    ValuePtr value;
    RestoreSources::ListPtr sources;
};

struct RestoreTrackDeleter {
    void operator()(RestoreTrack* track) const noexcept;
};
}

/// Which evaluations give a node a sample.
enum class Samples : std::uint8_t {
    /// The upstream gives an In. Each evaluation takes it.
    Every,
    /// The upstream gives a std::optional<In>. An evaluation that finds it
    /// empty takes nothing: the node's state and value stay as they were, and
    /// nothing is published.
    Present,
};

// ─────────────────────────────────────────────────────────────────────────────
// NodeImpl<Derived> — internal CRTP helper: reports NodeKind::TimeSeries and
// holds cached_ with the publish helper below. A concrete node derives
// StatefulNodeBase, not this.
// ─────────────────────────────────────────────────────────────────────────────
template<typename Derived>
class NodeImpl : public NodeBase, public std::enable_shared_from_this<Derived> {
public:
    NodeKind kind() const override { return NodeKind::TimeSeries; }

private:
    // Private, so `class Wrong : public NodeImpl<Other>` does not compile
    // (test_crtp_access). Derived is a friend, as the pattern asks, and so is
    // StatefulNodeBase, the one class that derives this and constructs it.
    NodeImpl() = default;
    friend Derived;
    template<typename D, typename Out, typename In, typename State>
    friend class StatefulNodeBase;

protected:
    /// Publish this evaluation's value: rebind cached_ and invalidate downstream
    /// if the policy says it changed, then endEval(). The no-argument
    /// NodeBase::notifyDownstream() it builds on stays reachable by that name.
    using NodeBase::notifyDownstream;
    void notifyDownstream(const ValuePtr& newV, EqualityPolicyPtr& eq);

    ValuePtr cached_;
};

// ─────────────────────────────────────────────────────────────────────────────
// StatefulNodeBase<Derived, Out, In, State>
//
// Holds what every single-input stateful node shares: name, upstream, equality
// policy, cache, and the IStatefulNode mixin.
// Derived::make() must pass its concrete shared_ptr to dag::wire() after
// construction, so the node participates in Engine::checkOrphans().
//
// Derived must implement three CRTP methods (enforced via static_assert):
//   Out  doCompute(const In& input, State& state)
//   void doSaveState(INodeState& s, const State& state) const
//   void doRestoreState(const INodeState& s, State& state)
// Read all required keys and check every value the node refuses before changing
// its state, cache or owned nodes. A class that keeps a snapshot key beside
// its state calls keepRestored() after those checks, before assigning state.
// A bag that does not hold every key may lack these keys: such a class supplies
// a stand-in. The optional fourth method,
//   std::optional<Out> doRestoredValue(const State& state) const
// gives the value to publish without taking a sample. Without that method,
// or when it returns no value, finishRestore leaves the node ready to sample
// as a new one. Otherwise it holds its restored value until an input fires
// (a pending sample counts), or a forced evaluation. A node overriding eval
// checks restorePending() after the clean return and returns evalRestored(ctx)
// before doing any work: that function re-enters eval to take a sample.
//
// The optional fifth method,
//   const In* doSample(const ValuePtr& pulled)
// gives the sample an evaluation takes out of the value it pulled, or null for
// none. With null, eval() calls no doCompute(): the state and the published
// value stay, nothing is told downstream, and the evaluation ends as a skip
// does, without counting as a sample for an evaluation observer. A node that
// has published nothing yet publishes Out{} then. A class without the method
// reads the pulled value as an In on every evaluation. A class that saves a
// `sampled` key must keep it false across evaluations that took nothing.
//
// The constructor is private and Derived is its friend, so `class Wrong :
// public StatefulNodeBase<Other, ...>` does not compile (test_crtp_access).
// ─────────────────────────────────────────────────────────────────────────────
template<typename Derived, typename Out, typename In, typename State>
class StatefulNodeBase : public NodeImpl<Derived>, public IStatefulNode {
public:
    std::string           name()   const override;
    std::vector<NodePtr>  inputs() const override;
    ValuePtr              eval(EvalContext& ctx) override;
    void saveState(INodeState& s)        const override;
    void restoreState(const INodeState& s)     override;
    void publishRestored() override;
    ValuePtr publishedValue() const override { return this->cached_; }
    void settleRestored(RestoreSources& sources) override;
    RestoreMark takeRestoreMark() override;
    void reduceReads(EvalContext& ctx, ReduceReads& out) override;

private:
    StatefulNodeBase(std::string name, NodePtr upstream,
                     EqualityPolicyPtr eq = nullptr);
    friend Derived;

protected:
    bool restorePending() const noexcept { return restore_ != nullptr; }
    bool restoredUnsampled() const noexcept;
    ValuePtr evalRestored(EvalContext& ctx);

    /// Keep a key read beside the state, before assigning the state itself.
    void keepRestored(detail::RestoreKept kept, ValuePtr value = {});
    /// Whether the node sampled, from the bag itself between restore halves.
    bool snapshotSampled() const;
    /// The published value (the snapshot's between restore halves), or null for
    /// a stand-in, no sample, or a floating-point number its saved double cannot give back.
    ValuePtr snapshotValue() const;

    State   state_{};
    NodePtr upstream_;
    EqualityPolicyPtr eq_;
    ValueSlot<Out> slot_;

private:
    std::string name_;
    std::unique_ptr<detail::RestoreTrack, detail::RestoreTrackDeleter> restore_;
    bool sampleWaiting() const;
    ValuePtr restoredValue();
};

// ─────────────────────────────────────────────────────────────────────────────
// Per-node State structs (defined before class bodies — required because the
// class template parameter list cannot reference an incomplete nested type).
// Each node's class body aliases its State with `using State = ...;`.
// ─────────────────────────────────────────────────────────────────────────────

struct EWMANodeState {
    double ewma        = 0.0;
    bool   initialized = false;
    /// The last update blended its sample into an average the node held, and
    /// did not take it whole as the first does. partials() reads it. It is not
    /// persisted: a restored value is a constant until its next update.
    bool   blended     = false;
};

struct EWMATickRateNodeState {
    double rate = 0.0;
};

template<typename T>
struct DeltaNodeState {
    T    prev{};
    bool hasPrev = false;
    /// The last update had a previous sample to subtract. partials() reads it,
    /// and it is not persisted, as EWMANodeState::blended is not.
    bool differenced = false;
};

template<typename T>
struct ThresholdNodeState {
    bool triggered = false;
};

struct DebounceCountNodeState {
    std::size_t count = 0;
};

struct LatchedDebounceNodeState {
    bool        latched = false;
    std::size_t count   = 0;
};

template<typename T>
struct RateLimiterNodeState {
    T    lastEmitted{};
    bool hasEmitted = false;
    /// The last update passed its sample on. partials() reads it, and it is not
    /// persisted, as EWMANodeState::blended is not.
    bool passed = false;
};

template<typename T>
struct DelayNodeState {
    RingBuffer<T> buf;
    bool          warm = false;
};

template<typename T>
struct WindowNodeState {
    std::deque<T> buf;
};

struct RollingMinMaxNodeEntry { double val; std::size_t idx; };

struct RollingMinMaxNodeState {
    RingBuffer<RollingMinMaxNodeEntry> minDeq, maxDeq;
    std::size_t tick = 0;
};

struct RollingSumNodeState {
    /// The window's samples, oldest first: the front's, then the back's.
    RingBuffer<double> buf;
    /// The sum the node publishes, front[frontHead] + backSum from its first
    /// update on. A restore sets it as saved, until the next update.
    double sum = 0.0;
    /// The front: front[frontHead, window) are the suffix sums of the window's
    /// oldest samples, oldest first, and front[window] is 0, the sum of an empty
    /// front. Sized to window + 1 in the constructor. frontHead is the window
    /// while the front is empty.
    std::vector<double> front;
    std::size_t frontHead = 0;
    /// The back: the running sum of the samples pushed since the last flip, from
    /// 0.0, in the order they were pushed.
    double backSum = 0.0;
};

/// The mean and M2 of one of RollingStats' front samples and every newer sample
/// in the front.
struct RollingStatsSuffix {
    double mean = 0.0;
    double M2   = 0.0;
};

struct RollingStatsState {
    RingBuffer<double> buf;
    /// The stats the node publishes: the front and the back combined, and the
    /// mean and spread from before the last sample joined.
    double mean       = 0.0;
    double M2         = 0.0;
    double prevMean   = 0.0;
    double prevStddev = 0.0;
    std::size_t count = 0;
    /// The front: front[frontHead, frontEnd) are the suffixes of the window's
    /// oldest samples, oldest first. Sized to the window in the constructor.
    std::vector<RollingStatsSuffix> front;
    std::size_t frontHead = 0;
    std::size_t frontEnd  = 0;
    /// The back: Welford's running count, mean and M2 of the samples pushed since
    /// the last flip, or since a restore, which sets them to the snapshot's
    /// number of samples and its stats.
    std::size_t backCount = 0;
    double      backMean  = 0.0;
    double      backM2    = 0.0;
};

struct ZScoreNodeState {};

struct OutlierGateNodeState {
    bool lastWasOutlier = false;
};

// The flags that partials() reads sit in the padding after each state's
// double, so no node is larger for them.
static_assert(sizeof(EWMANodeState) == sizeof(double) + alignof(EWMANodeState));
static_assert(sizeof(DeltaNodeState<double>)
              == sizeof(double) + alignof(DeltaNodeState<double>));
static_assert(sizeof(RateLimiterNodeState<double>)
              == sizeof(double) + alignof(RateLimiterNodeState<double>));

// ─────────────────────────────────────────────────────────────────────────────
// WindowNode<T>
// Keeps the last `capacity` values. Output: std::deque<T>.
// A snapshot with more than `capacity` samples is refused without changing the window.
// Integral samples are saved losslessly as pairs of 32-bit limbs. Legacy
// double samples must be whole and within T's range; the double T's greatest
// value rounds to restores as that greatest value.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class WindowNode
    : public StatefulNodeBase<WindowNode<T>, std::deque<T>, T, WindowNodeState<T>>,
      public IWindowed {
public:
    using State = WindowNodeState<T>;

    static std::shared_ptr<WindowNode<T>> make(
        std::string name, NodePtr upstream, std::size_t capacity);

    const std::deque<T>& window() const;
    bool full() const;

    // IWindowed
    std::size_t capacity() const noexcept override { return cap_; }
    std::size_t filled()   const noexcept override { return this->state_.buf.size(); }
    NodePtr windowStatusNode() const override;

    std::deque<T> doCompute(const T& x, State& s);
    std::optional<std::deque<T>> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    WindowNode(std::string n, NodePtr up, std::size_t cap);
    std::size_t cap_;
    mutable std::weak_ptr<INode> windowStatusNode_;
};

// ─────────────────────────────────────────────────────────────────────────────
// RollingStats — the mean and the variance of the last `window` samples.
// Output: double (the mean — use stddev()/variance() for the rest).
// Sharing one node avoids duplicating its state for ZScore etc.
//
// Two stacks. The window splits into a front, its oldest samples, and a back,
// its newest. The back keeps Welford's running mean and M2. The front keeps,
// for each of its samples, the mean and M2 of that sample and every newer one
// in the front (its suffix), built in one backward pass when the front runs
// out: the flip, which moves every sample in the window to the front and
// empties the back. An eviction steps to the next suffix, and the stats are the
// front's oldest suffix and the back, combined by Chan, Golub and LeVeque's
// pairwise update.
//
// So the stats come from the samples in the window and from nothing else, and
// the rounding a sample's arithmetic left goes when the sample does. A window
// of zeros reads 0 and a spread of 0. A window of one value reads that value
// and a spread of 0, so a ZScoreNode scores 0 against it. The mean of samples
// that are all at least 0 is never negative. A sample that is not finite makes
// the stats not finite while it is in the window, and no longer. The error is
// that of Welford's update over at most `window` samples, however long the
// node runs. Until the window first fills nothing is evicted, and the stats are
// Welford's running stats of every sample so far.
//
// O(1) amortised: the flip is one pass over the window per `window` pushes.
// The node holds 24 bytes per window slot, the sample and its suffix.
//
// A snapshot holds the samples, stats and front size. restoreState() rebuilds
// the front from its oldest samples and the back from its newest, so a node
// continues the same split as the one saved. A snapshot without a front size
// restores with every sample in the back for compatibility. A snapshot of more
// samples than the window, or with a count other than its number of samples, is
// refused before the samples or stats change.
//
// `window` is at least 1 and less than SIZE_MAX: make() throws
// std::invalid_argument for 0 and for SIZE_MAX.
//
// `samples` says what the upstream gives. With Samples::Every, the default, it
// gives a double and each evaluation takes it. With Samples::Present it gives a
// std::optional<double>, and the window holds the samples that were present:
// an evaluation that finds none changes neither the window, the stats, count()
// nor filled(), and publishes nothing. That is the form for a series that has
// no value yet, such as one computed from a delay that is still warming up; a
// number standing in for the missing value would be averaged in as a sample.
// Before its first sample a Present window's value is 0.0, what mean() gives a
// window of no samples; count() and the window status tell it from a mean of 0.
// A snapshot is the same in both forms, and one restores into the other.
//
// A Present window takes a std::optional<double> and not a double, so it gives
// no partials and no reduction step: a barrier to a tape and to a Reduction.
// ─────────────────────────────────────────────────────────────────────────────
class RollingStats
    : public StatefulNodeBase<RollingStats, double, double, RollingStatsState>,
      public IWindowed {
public:
    using State = RollingStatsState;

    static std::shared_ptr<RollingStats> make(
        std::string name, NodePtr upstream, std::size_t window,
        EqualityPolicyPtr eq = nullptr, Samples samples = Samples::Every);

    /// What the upstream gives, as make() was told.
    Samples samples() const noexcept { return samples_; }

    // Accessors — valid after eval()
    double      mean()     const;
    double      variance() const;
    double      stddev()   const;
    std::size_t count()    const;
    /// Stats computed BEFORE the current sample was pushed — for outlier detection.
    double prevMean()   const;
    double prevStddev() const;
    /// The sample the most recent update scored, if the window holds one.
    std::optional<double> newestSample() const;

    // IWindowed
    std::size_t capacity() const noexcept override { return window_; }
    std::size_t filled()   const noexcept override { return state_.count; }
    NodePtr windowStatusNode() const override;

    /// 1/count: the mean of count samples moves by 1/count of a move in one.
    /// None from a Samples::Present window.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// A step that gives the mean, had the sample the node last took been
    /// another one. Null from a Samples::Present window.
    std::unique_ptr<IReduceStep> reduceStep() override;

    /// The double an evaluation takes out of the pulled value, or null when a
    /// Samples::Present window finds the std::optional empty.
    const double* doSample(const ValuePtr& pulled) const;
    double doCompute(const double& x, State& s);
    std::optional<double> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    class Step;

    RollingStats(std::string n, NodePtr up, std::size_t w,
                 EqualityPolicyPtr eq, Samples samples);
    void push(double x, State& s);
    /// Move every sample in the window to the front, and empty the back.
    static void flip(State& s);
    /// Welford's update of the back with x.
    static void pushBack(double x, State& s);

    std::size_t window_;
    Samples     samples_;
    mutable std::weak_ptr<INode> windowStatusNode_;
};

using RollingStatsPtr = std::shared_ptr<RollingStats>;

// ─────────────────────────────────────────────────────────────────────────────
// RollingSumNode — the sum of the last `window` samples.
// Output: double
//
// Two stacks. The window splits into a front, its oldest samples, and a back,
// its newest. The back keeps the running sum of the samples pushed since the
// last flip. The front keeps, for each of its samples, the sum of that sample
// and every newer one in the front (its suffix), built in one backward pass
// when the front runs out: the flip, which moves every sample in the window to
// the front and empties the back. An eviction steps to the next suffix, and the
// sum is the front's oldest suffix plus the back's sum. Nothing is subtracted.
//
// So the sum comes from the samples in the window and from nothing else, and
// the rounding a sample's arithmetic left goes when the sample does. A window
// of zeros reads 0. The sum of samples that are all at least 0 is never
// negative. A sample that is not finite makes the sum not finite while it is in
// the window, and no longer, so a NaN sum clears once the NaN has left. A large
// sample leaves nothing behind: once it has left, no sum the node reads took it
// in. The error is that of adding at most `window` samples, however long the
// node runs. Until the window first fills nothing is evicted, and the sum is the
// running sum of every sample so far, 0.0 + x₁ + … + xₙ in that order.
//
// O(1) amortised, and nothing is copied, where a WindowNode and a fold copy the
// window out and re-sum it on every tick: the flip is one pass over the window
// per `window` pushes. The node holds 16 bytes per window slot, the sample and
// its suffix.
//
// A snapshot holds the samples, the sum and, under the key sinceRecompute, the
// back's count. The sum restores as saved, and is read until the node next
// takes a sample. restoreState() puts the newest sinceRecompute samples in the
// back and the rest in the front, as the saved node held them, so a restored
// node continues the one saved to the bit. A snapshot of more samples than the
// window is refused: restoreState() throws std::runtime_error, naming the node,
// the snapshot's length and the window, before it changes anything.
//
// `window` is at least 1 and less than SIZE_MAX: make() throws
// std::invalid_argument for 0 and for SIZE_MAX.
// ─────────────────────────────────────────────────────────────────────────────
class RollingSumNode
    : public StatefulNodeBase<RollingSumNode, double, double, RollingSumNodeState>,
      public IWindowed {
public:
    using State = RollingSumNodeState;

    static std::shared_ptr<RollingSumNode> make(
        std::string name, NodePtr upstream, std::size_t window,
        EqualityPolicyPtr eq = nullptr);

    double sum() const { return state_.sum; }

    // IWindowed
    std::size_t capacity() const noexcept override { return window_; }
    std::size_t filled()   const noexcept override { return state_.buf.size(); }
    NodePtr windowStatusNode() const override;

    /// 1: the latest sample is one term of the sum.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// A step that gives the sum, had the sample the node last took been
    /// another one.
    std::unique_ptr<IReduceStep> reduceStep() override;

    double doCompute(const double& x, State& s);
    std::optional<double> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    class Step;

    RollingSumNode(std::string n, NodePtr up, std::size_t w, EqualityPolicyPtr eq);
    /// Move every sample in the buffer to the front, and empty the back: the
    /// suffix sums in one pass, newest first. Out of line ([[gnu::noinline]] at
    /// the definition), so that the pass is not on the path of a push that does
    /// not flip.
    static void flip(State& s);

    std::size_t window_;
    mutable std::weak_ptr<INode> windowStatusNode_;
};

using RollingSumNodePtr = std::shared_ptr<RollingSumNode>;

// ─────────────────────────────────────────────────────────────────────────────
// RollingMinMaxNode
// Sliding min and max via two monotonic deques, O(1) amortized.
// Output: std::pair<double,double>  {min, max}
// Snapshot ticks count from the oldest sample covered: `tick` is the number
// covered, so a larger window fills on from that count. Legacy snapshots
// (e.g. v1.4.0) count from the first sample taken; when the window grows,
// filled() can therefore report full before the missing history is replaced.
// Restore drops candidates older than this window; even at zero, the newest remains.
// It rebases the retained ticks to the oldest sample covered. Each deque must
// have one tick per value, whole, nonnegative, strictly increasing and below `tick`.
// `window` is less than SIZE_MAX: make() throws std::invalid_argument for
// SIZE_MAX.
// ─────────────────────────────────────────────────────────────────────────────
class RollingMinMaxNode
    : public StatefulNodeBase<RollingMinMaxNode,
                               std::pair<double,double>, double,
                               RollingMinMaxNodeState>,
      public IWindowed {
public:
    using State = RollingMinMaxNodeState;
    using Entry = RollingMinMaxNodeEntry;

    static std::shared_ptr<RollingMinMaxNode> make(
        std::string name, NodePtr upstream, std::size_t window);

    // Each push advances tick, starting at the snapshot's count after restore.
    std::size_t capacity() const noexcept override { return window_; }
    std::size_t filled()   const noexcept override {
        return state_.tick < window_ ? state_.tick : window_;
    }
    NodePtr windowStatusNode() const override;

    std::pair<double,double> doCompute(const double& x, State& s);
    std::optional<std::pair<double, double>> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    RollingMinMaxNode(std::string n, NodePtr up, std::size_t w);
    void push(double x, State& s);

    std::size_t window_;
    mutable std::weak_ptr<INode> windowStatusNode_;
};

// ─────────────────────────────────────────────────────────────────────────────
// EWMANode — Exponential Weighted Moving Average
// alpha in (0,1]: weight of the newest sample (higher = more reactive).
// Output: double
// ─────────────────────────────────────────────────────────────────────────────
class EWMANode
    : public StatefulNodeBase<EWMANode, double, double, EWMANodeState> {
public:
    using State = EWMANodeState;

    static std::shared_ptr<EWMANode> make(
        std::string name, NodePtr upstream, double alpha,
        EqualityPolicyPtr eq = nullptr);

    bool isInitialized() const { return state_.initialized; }

    /// α once the node holds an average to blend into, and 1 for the first
    /// sample, which it takes whole.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// A step that gives the average, had the sample the node last took been
    /// another one.
    std::unique_ptr<IReduceStep> reduceStep() override;

    double doCompute(const double& x, State& s);
    std::optional<double> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    class Step;

    EWMANode(std::string n, NodePtr up, double a, EqualityPolicyPtr eq);
    double alpha_;
};

// ─────────────────────────────────────────────────────────────────────────────
// EWMATickRateNode — EWMA-smoothed tick occurrence rate
// Counts trigger firings (each eval = 1 occurrence) via exponential decay.
// Unlike EWMANode, the upstream value is ignored — only its firing matters.
// Output: double. Each eval sets rate = alpha + (1 − alpha)·rate from an initial
// 0, so it converges toward 1.0 as evaluations continue.
// ─────────────────────────────────────────────────────────────────────────────
class EWMATickRateNode
    : public StatefulNodeBase<EWMATickRateNode, double, double, EWMATickRateNodeState> {
public:
    using State = EWMATickRateNodeState;

    static std::shared_ptr<EWMATickRateNode> make(
        std::string name, NodePtr trigger, double alpha,
        EqualityPolicyPtr eq = nullptr);

    /// No input: the rate counts evaluations and never reads the sample.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// No input: the rate counts evaluations, and never reads the sample. So
    /// to a Reduction the node is a constant at every point.
    void reduceReads(EvalContext& ctx, ReduceReads& out) override;

    double doCompute(const double& /*trigger*/, State& s);
    std::optional<double> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    EWMATickRateNode(std::string n, NodePtr trigger, double alpha,
                     EqualityPolicyPtr eq);
    double alpha_;
};

// ─────────────────────────────────────────────────────────────────────────────
// DeltaNode<T>  —  value − previous value (first difference)
// Output: T  (zero on first tick)
// A signed integral difference outside T throws std::overflow_error without
// advancing the previous sample. Unsigned differences wrap modulo T's range.
// An integral previous sample follows WindowNode's whole-number and maximum rules.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class DeltaNode
    : public StatefulNodeBase<DeltaNode<T>, T, T, DeltaNodeState<T>> {
public:
    using State = DeltaNodeState<T>;

    static std::shared_ptr<DeltaNode<T>> make(std::string name, NodePtr upstream);

    /// 1 once there is a previous sample to subtract. No input for the first
    /// update, whose value is T{} whatever the sample. None at a T other than
    /// double.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    T    doCompute(const T& x, State& s);
    std::optional<T> doRestoredValue(const State& st) const;
    /// With a previous sample, save the published difference under `delta`
    /// (or `deltaExact` for integral T).
    /// Write `standIn` instead for a stand-in or a floating-point value its
    /// double cannot give back.
    void doSaveState(INodeState& s, const State& st) const;
    /// Without a saved difference, keep the value held or use zero. Refuse
    /// `standIn` true beside `delta` before changing the node.
    void doRestoreState(const INodeState& s, State& st);

private:
    DeltaNode(std::string n, NodePtr up);
};

// ─────────────────────────────────────────────────────────────────────────────
// ThresholdNode<T> — a level detector with hysteresis.
// Output: bool — true from the tick the value crosses the level until it moves
// back by more than `hysteresis` the other way. Above: x > level triggers and
// x < level − hysteresis releases; Below mirrors it. Hysteresis prevents chatter
// near the level.
// Pair with DebounceCountNode to require N consecutive true ticks.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class ThresholdNode
    : public StatefulNodeBase<ThresholdNode<T>, bool, T, ThresholdNodeState<T>> {
public:
    using State = ThresholdNodeState<T>;
    enum class Direction : std::uint8_t { Above, Below };

    static std::shared_ptr<ThresholdNode<T>> make(
        std::string name, NodePtr upstream,
        T level, Direction dir = Direction::Above, T hysteresis = T{});

    bool doCompute(const T& x, State& s);
    std::optional<bool> doRestoredValue(const State& st) const;
    /// Save `sampled` even when false: the trigger alone cannot distinguish
    /// an unsampled node. A snapshot from before this key counts as sampled.
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    ThresholdNode(std::string n, NodePtr up, T l, Direction d, T h);
    T level_, hys_;
    Direction dir_;
};

// ─────────────────────────────────────────────────────────────────────────────
// ZScoreNode
// (x − μ) / σ  using a single shared RollingStats node, with μ and σ taken
// before x joins the window. 0 while σ < 1e-12, as on the first samples.
// The stats' window status includes x: when it first reads full, the score
// used one fewer sample than the window. The next score uses a full window.
// Output: double
// Overrides eval() to also drive the inner RollingStats node each cycle.
// ─────────────────────────────────────────────────────────────────────────────
class ZScoreNode
    : public StatefulNodeBase<ZScoreNode, double, double, ZScoreNodeState> {
public:
    using State = ZScoreNodeState;

    /// stats must already have upstream wired; pass it in so it can be shared.
    static std::shared_ptr<ZScoreNode> make(
        std::string name, NodePtr upstream,
        RollingStatsPtr stats,
        EqualityPolicyPtr eq = nullptr);

    /// Convenience: creates its own RollingStats internally. `window` is at least
    /// 1 and less than SIZE_MAX: make() throws std::invalid_argument for 0 and
    /// for SIZE_MAX, naming this node and not that RollingStats.
    static std::shared_ptr<ZScoreNode> make(
        std::string name, const NodePtr& upstream, std::size_t window,
        EqualityPolicyPtr eq = nullptr);

    ValuePtr eval(EvalContext& ctx) override;
    RollingStats& stats();

    /// The z-score of x against a mean and a spread: (x − mean)/stddev, and 0
    /// where the spread is too small to measure against. eval() and the steps
    /// that apply it to another sample share this one expression.
    static double score(double x, double mean, double stddev) noexcept;

    /// 1/σ, with σ the spread before the sample joined the window, as eval()
    /// takes it. No input where σ is too small to divide by, and z is 0. It
    /// reads σ from the stats node, so it holds for a stats node over the same
    /// upstream, as the make() that builds one gives.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// A step that gives the z-score of another sample, against the mean and
    /// the spread the node last scored against.
    std::unique_ptr<IReduceStep> reduceStep() override;
    /// The sample, where there is a spread to measure it against. Where there
    /// is none the score is 0 whatever the sample, and the node reads nothing.
    void reduceReads(EvalContext& ctx, ReduceReads& out) override;

    // Trivial stub — eval() is overridden; doCompute is not called via the base scaffold.
    double doCompute(const double&, State&) { return 0.0; }
    std::optional<double> doRestoredValue(const State&) const;
    void doSaveState(INodeState& s, const State&) const;
    void doRestoreState(const INodeState& s, State&);
    /// The stats may have another reader, even if only this node was restored.
    void publishRestored() override;
    void settleRestored(RestoreSources& sources) override;

private:
    class Step;

    ZScoreNode(std::string n, NodePtr up,
               RollingStatsPtr stats,
               EqualityPolicyPtr eq);

    /// Below this spread the z-score is 0: there is nothing to measure against.
    static constexpr double kFlat = 1e-12;

    RollingStatsPtr stats_;
};

// ─────────────────────────────────────────────────────────────────────────────
// OutlierGateNode
// Passes raw if |z| < threshold, else substitutes rolling mean.
// Shares one RollingStats between the z-score and mean lookups.
// Output: double
// Overrides eval() to also drive the inner ZScoreNode each cycle.
// `window` is at least 1 and less than SIZE_MAX: make() throws
// std::invalid_argument for 0 and for SIZE_MAX, naming this node and not the
// RollingStats it builds.
// ─────────────────────────────────────────────────────────────────────────────
class OutlierGateNode
    : public StatefulNodeBase<OutlierGateNode, double, double, OutlierGateNodeState> {
public:
    using State = OutlierGateNodeState;

    static std::shared_ptr<OutlierGateNode> make(
        std::string name, const NodePtr& upstream, std::size_t window, double zThreshold = 3.0,
        EqualityPolicyPtr eq = nullptr);

    ValuePtr eval(EvalContext& ctx) override;
    bool lastWasOutlier() const;
    RollingStats& stats() { return zNode_->stats(); }

    /// 1 for a sample that passes, which is the value, and 1/count for one
    /// that is gated, which the rolling mean holds as one sample of count.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// A step that gates another sample as the node's last update would have:
    /// against the mean and the spread it scored against, with the rolling
    /// mean that holds the sample when it is gated.
    std::unique_ptr<IReduceStep> reduceStep() override;

    // Trivial stub — eval() is overridden; doCompute is not called via the base scaffold.
    double doCompute(const double&, State&) { return 0.0; }
    std::optional<double> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    class Step;

    OutlierGateNode(std::string n, NodePtr up,
                    std::shared_ptr<ZScoreNode> z, double thr,
                    EqualityPolicyPtr eq);

    std::shared_ptr<ZScoreNode> zNode_;
    double threshold_;
};

// ─────────────────────────────────────────────────────────────────────────────
// RateLimiterNode<T>
// Only emits a new value downstream if |Δ from last emission| >= minDelta; the
// first value is always emitted.
// Integral distances are compared exactly, including across signed extremes.
// Other numeric types must support operator- and std::abs.
// An integral last emission follows WindowNode's whole-number and maximum rules.
// Output: T (last emitted value)
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class RateLimiterNode
    : public StatefulNodeBase<RateLimiterNode<T>, T, T, RateLimiterNodeState<T>> {
public:
    using State = RateLimiterNodeState<T>;

    static std::shared_ptr<RateLimiterNode<T>> make(
        std::string name, NodePtr upstream, T minDelta);

    // No invalidation override: NodeBase's default — mark self Dirty, tell
    // downstream Maybe — is the suppression a limiter needs. A consumer is told
    // something upstream moved, and finds out whether it matters by pulling. If
    // this node does not emit, a Lazy consumer skips; an EAGER consumer
    // recomputes on every upstream change, as Eager means. Suppression is opt-in,
    // by declaring the consumer Lazy. A limiter wired mid-graph propagates its
    // release: see
    // ValueSlot.RateLimiterWiredMidGraphPropagatesItsReleaseThroughTheEngine.

    /// 1 when the last update passed its sample on. No input when it held the
    /// sample back. None at a T other than double.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    T    doCompute(const T& x, State& s);
    std::optional<T> doRestoredValue(const State& st) const;
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    RateLimiterNode(std::string n, NodePtr up, T d);
    T minDelta_;
};

// ─────────────────────────────────────────────────────────────────────────────
// DebounceCountNode
// Propagates true only after the upstream bool has been true for
// `required` consecutive ticks.  Resets immediately on false.
// Output: bool
// ─────────────────────────────────────────────────────────────────────────────
class DebounceCountNode
    : public StatefulNodeBase<DebounceCountNode, bool, bool, DebounceCountNodeState> {
public:
    using State = DebounceCountNodeState;

    static std::shared_ptr<DebounceCountNode> make(
        std::string name, NodePtr upstream, std::size_t required);

    bool doCompute(const bool& in, State& s);
    std::optional<bool> doRestoredValue(const State& st) const;
    /// Save `sampled` even when false: zero samples and a false sample both
    /// give a count of zero. A snapshot from before this key counts as sampled.
    void doSaveState(INodeState& s, const State& st) const;
    void doRestoreState(const INodeState& s, State& st);

private:
    DebounceCountNode(std::string n, NodePtr up, std::size_t req);
    std::size_t required_;
};

// ─────────────────────────────────────────────────────────────────────────────
// LatchedDebounceNode
// Input:  bool (typically from ThresholdNode)
// Output: std::optional<bool>
//           true    — onset:    N consecutive true ticks confirmed; latch was clear
//           false   — resolved: upstream went false; latch was set
//           nullopt — no transition. The first nullopt after a transition is a
//                     change of value, so it propagates and reaches an output
//                     callback. Later ones are equal, and are suppressed.
//
// Combines debounce counting and edge detection in a single stateful node.
// Resolved transitions are immediate (no debounce on the falling edge) — the
// upstream ThresholdNode's hysteresis already prevents chatter there.
// ─────────────────────────────────────────────────────────────────────────────
class LatchedDebounceNode
    : public StatefulNodeBase<LatchedDebounceNode,
                              std::optional<bool>, bool,
                              LatchedDebounceNodeState> {
public:
    using State = LatchedDebounceNodeState;

    static std::shared_ptr<LatchedDebounceNode> make(
        std::string name, NodePtr upstream, std::size_t required);

    std::optional<bool> doCompute(const bool& x, State& s);
    std::optional<std::optional<bool>> doRestoredValue(const State&) const;
    /// Save `sampled` and, after a sample, whether it was an `edge`. If
    /// holding a stand-in, save `standIn` instead of `edge`.
    void doSaveState(INodeState& s, const State& st) const;
    /// A legacy snapshot counts as sampled. Without an edge key keep the
    /// edge held, or no edge. Refuse `standIn` true beside `edge`.
    void doRestoreState(const INodeState& s, State& st);

private:
    LatchedDebounceNode(std::string n, NodePtr up, std::size_t req);
    std::size_t required_;
};

// ─────────────────────────────────────────────────────────────────────────────
// DelayNode<T>
// N-tick ring buffer.  Returns the value from exactly N ticks ago.
// On the first N ticks the output is `initialValue` (default T{}).
// A snapshot of more than N samples is refused without changing the buffer or warm flag.
// Integral samples follow WindowNode's whole-number and maximum rules.
// With fewer than N restored samples, the node gives initialValue until its
// buffer fills and it takes one more sample.
// Output: T
// `delay` is less than SIZE_MAX: make() throws std::invalid_argument for
// SIZE_MAX.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class DelayNode
    : public StatefulNodeBase<DelayNode<T>, T, T, DelayNodeState<T>>,
      public IWindowed {
public:
    using State = DelayNodeState<T>;

    static std::shared_ptr<DelayNode<T>> make(
        std::string name, NodePtr upstream, std::size_t delay,
        T initialValue = T{},
        EqualityPolicyPtr eq = nullptr);

    /// How many ticks have been buffered so far.
    std::size_t bufferedCount() const;
    /// True from the push that emits a real delayed sample. A restore keeps
    /// this flag only if the saved node was warm and held exactly delay samples.
    bool isWarm() const;

    // Warm-up counts the buffered samples and, once warm, the sample emitted.
    // A delay of zero is therefore full on its first push, not before.
    std::size_t capacity() const noexcept override { return delay_ + 1; }
    std::size_t filled()   const noexcept override {
        return this->state_.buf.size() + static_cast<std::size_t>(this->state_.warm);
    }
    NodePtr windowStatusNode() const override;

    /// No input for a delay of a tick or more, whose value is an older sample
    /// or the initial value. 1 for a delay of 0, which passes the sample on,
    /// and none for one at a T other than double.
    bool partials(EvalContext& ctx, aad::Partials& out) override;

    /// With a delay of 0, a step that passes its sample through. Null with a
    /// delay of a tick or more, where the node reads nothing and needs none.
    std::unique_ptr<IReduceStep> reduceStep() override;
    /// The sample, with a delay of 0. With a delay of a tick or more the value
    /// is an older sample, or the initial value, so the node reads nothing and
    /// is a constant to a Reduction at every point.
    void reduceReads(EvalContext& ctx, ReduceReads& out) override;

    T    doCompute(const T& x, State& s);
    std::optional<T> doRestoredValue(const State& st) const;
    /// When warm, save `delayed` (or `delayedExact` for integral T), or
    /// `standIn` under the same rules as DeltaNode.
    void doSaveState(INodeState& s, const State& st) const;
    /// Warm without a saved value, keep the value held or use initialValue.
    /// Refuse `standIn` true beside `delayed` before changing the node.
    void doRestoreState(const INodeState& s, State& st);

private:
    class Step;

    DelayNode(std::string n, NodePtr up, std::size_t delay,
              T initial, EqualityPolicyPtr eq);
    std::size_t delay_;
    T initial_;
    mutable std::weak_ptr<INode> windowStatusNode_;
};

// ─────────────────────────────────────────────────────────────────────────────
// makeTimeDelayNode<T> — TIME-based delay (contrast DelayNode's N-*tick* delay).
//
// Output at each eval is the value that was current at (now − horizonUs): the
// most recent sample at or before that instant. Unlike a tick-count delay this is
// robust to irregular update cadence (a quiet stream vs a busy one) and is
// replay-correct — the horizon is measured in the SAME time base as the `timeUs`
// input, whatever that is.
//
// Inputs (the "time as a DAG input" design — pure, no wall-clock read):
//   value  : the observed series.
//   timeUs : a monotonic microsecond clock supplied as a DAG input by the app
//            (real steady_clock live · ReplayClock in replay · the app's own cycle
//            clock). Time flows as data, so the node depends only on its inputs and
//            is deterministic under replay.
//
// Output std::optional<T>: nullopt until at least horizonUs of history exists
//   (warm-up), so downstream gates on has_value(); the default
//   TypedEqualityPolicy<optional<T>> suppresses the nullopt==nullopt stretch.
//
// State is a captured deque of (time, value) samples — the "ComputeNode +
// captured state" pattern (a two-input node cannot use single-input
// StatefulNodeBase), so the node is Eager, the default. It is deliberately NOT
// persisted: timestamps are relative to the supplied clock, whose epoch need not
// survive a restart, so a restored buffer could be meaningless, and at
// seconds-scale horizons re-warming costs nothing.
template<typename T>
ComputeNodePtr<std::optional<T>, T, std::int64_t>
makeTimeDelayNode(std::string name, NodePtr value, NodePtr timeUs,
                  std::int64_t horizonUs, EqualityPolicyPtr eq = nullptr);

} // namespace dag::ts

#include "dag_timeseries.inl"
