// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_engine.inl — implementation of all dag_engine.hpp declarations
// Included at the bottom of dag_engine.hpp; never include this file directly.

#pragma once

#include <algorithm>
#include <cmath>
#include <spdlog/spdlog.h>

#include "dag_thread_fence.hpp"

namespace dag::async {

// ─────────────────────────────────────────────────────────────────────────────
// RollingCycleWindow
// ─────────────────────────────────────────────────────────────────────────────

inline RollingCycleWindow::RollingCycleWindow(std::size_t window)
    : buf_(window + 1), window_(window)
{
    if (window == 0)
        throw std::invalid_argument("RollingCycleWindow: window must be >= 1");
    // The buffer holds a slot more than the window. For SIZE_MAX that count wraps to 0, and record()'s first push would
    // throw, from the destructor that times a cycle, where a throw ends the process. buf_(0) allocates nothing, so the
    // check can follow it. A smaller window too large to hold is refused by buf_'s allocation.
    if (window == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument("RollingCycleWindow: window must be < SIZE_MAX");
}

inline void RollingCycleWindow::record(uint64_t ns) {
    std::lock_guard<std::mutex> lk(mu_);
    if (buf_.size() == window_) {
        sum_ -= buf_.front();
        buf_.pop_front();
    }
    buf_.push_back(ns);
    sum_ += ns;
}

inline double RollingCycleWindow::meanUs() const {
    std::lock_guard<std::mutex> lk(mu_);
    return buf_.empty() ? 0.0
        : static_cast<double>(sum_) / static_cast<double>(buf_.size()) / 1'000.0;
}

// ─────────────────────────────────────────────────────────────────────────────
// CycleSeqLock
// ─────────────────────────────────────────────────────────────────────────────

inline CycleSeqLock::WriteScope::WriteScope(CycleSeqLock& lock) : lock_(lock) {
    lock_.writer_.store(std::this_thread::get_id(), std::memory_order_relaxed);
    lock_.seq_.fetch_add(1, std::memory_order_relaxed);
    dag::threadFence<std::memory_order_release>();
}

inline CycleSeqLock::WriteScope::~WriteScope() {
    dag::threadFence<std::memory_order_release>();
    lock_.seq_.fetch_add(1, std::memory_order_relaxed);
    lock_.writer_.store(std::thread::id{}, std::memory_order_relaxed);
}

template<typename F>
auto CycleSeqLock::readConsistent(F&& fn, const std::string_view what,
                                  std::size_t maxAttempts) const
    -> std::decay_t<std::invoke_result_t<F&>>
{
    if (maxAttempts == 0)
        throw std::invalid_argument("CycleSeqLock::readConsistent: maxAttempts must be >= 1");

    // Inside our own open cycle (e.g. replay's exhaustion callback): nothing can race us, and
    // the cycle cannot close until we return.
    if (writer_.load(std::memory_order_relaxed) == std::this_thread::get_id())
        return fn();

    for (std::size_t attempt = 1;; ++attempt) {
        uint64_t before = seq_.load(std::memory_order_relaxed);
        while (before & 1u) {
            std::this_thread::yield();
            before = seq_.load(std::memory_order_relaxed);
        }
        dag::threadFence<std::memory_order_acquire>();   // pairs with WriteScope's fences
        auto result = fn();
        dag::threadFence<std::memory_order_acquire>();
        if (seq_.load(std::memory_order_relaxed) == before)
            return result;
        if (attempt == maxAttempts) {
            spdlog::warn("CycleSeqLock: {} interrupted by a cycle {} times in a row — returning a "
                         "possibly inconsistent read", what, maxAttempts);
            return result;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// BasicWakeState
// ─────────────────────────────────────────────────────────────────────────────

namespace detail {

template<typename Mutex, typename CondVar>
bool BasicWakeState<Mutex, CondVar>::beginRun() {
    auto state = runState_.load();
    for (;;) {
        if (state == RunState::running || state == RunState::stopping) return false;
        const auto next = state == RunState::idle ? RunState::running : RunState::stopping;
        if (runState_.compare_exchange_weak(state, next)) return true;
    }
}

template<typename Mutex, typename CondVar>
void BasicWakeState<Mutex, CondVar>::endRun() { runState_.store(RunState::idle); }

template<typename Mutex, typename CondVar>
bool BasicWakeState<Mutex, CondVar>::running() const { return runState_.load() == RunState::running; }

template<typename Mutex, typename CondVar>
void BasicWakeState<Mutex, CondVar>::signalWork() {
    {
        std::lock_guard<Mutex> lk(mu_);
        hasWork_ = true;
    }
    cv_.notify_one();
}

template<typename Mutex, typename CondVar>
void BasicWakeState<Mutex, CondVar>::requestStop() {
    // Under mu_, or the notification below can fall between the waiter's test and its block.
    {
        std::lock_guard<Mutex> lk(mu_);
        auto state = runState_.load();
        while (state == RunState::idle || state == RunState::running) {
            const auto next = state == RunState::idle ? RunState::stopPending : RunState::stopping;
            if (runState_.compare_exchange_weak(state, next)) break;
        }
    }
    cv_.notify_all();
}

template<typename Mutex, typename CondVar>
bool BasicWakeState<Mutex, CondVar>::waitForWork() {
    std::unique_lock<Mutex> lk(mu_);
    cv_.wait(lk, [this] { return hasWork_ || !running(); });
    if (!running()) return false;
    hasWork_ = false;
    return true;
}

} // namespace detail

// ─────────────────────────────────────────────────────────────────────────────
// Construction
// ─────────────────────────────────────────────────────────────────────────────

inline Engine::Engine(std::size_t rollingWindow)
    : rollingCycles_(rollingWindow)
{}

// ─────────────────────────────────────────────────────────────────────────────
// State store
// ─────────────────────────────────────────────────────────────────────────────

inline void Engine::setStateStore(std::shared_ptr<IStateStore> store) {
    store_ = std::move(store);
}

inline Engine::StatefulList Engine::snapshotNodes() const {
    auto nodes = discoverStatefulNodes();
    nodes.insert(nodes.end(), feedback_.begin(), feedback_.end());
    return nodes;
}

inline Engine::SnapshotScope::SnapshotScope(const Engine& engine, std::string_view call)
    : engine_(engine), lock_(engine.cycleMu_)
{
    engine.refuseInCycle(call);
    if (engine.snapshotInFlight_)
        throw std::runtime_error("Engine snapshot called during a snapshot");
    engine.snapshotInFlight_ = true;
}

inline Engine::SnapshotScope::~SnapshotScope() {
    engine_.snapshotInFlight_ = false;
}

inline void Engine::saveState() const {
    const SnapshotScope scope(*this, "saveState");
    if (!store_) return;
    store_->save(snapshotNodes());
}

inline bool Engine::restoreState() {
    const SnapshotScope scope(*this, "restoreState");
    if (!store_) return false;
    auto nodes = snapshotNodes();
    // A previous restore may have thrown or returned false. Only marks made
    // during this call belong to this snapshot.
    for (const auto& node : nodes) node->takeRestoreMark();
    try {
        if (!store_->restore(nodes)) return false;
    } catch (...) {
        // The store may have published a clean output before it threw.
        std::fill(due_.begin(), due_.end(), true);
        throw;
    }
    // Our own finishRestore() can also stop part-way through publication.
    std::fill(due_.begin(), due_.end(), true);
    bool unfinished = false;
    std::erase_if(nodes, [&](const auto& node) {
        const auto mark = node->takeRestoreMark();
        if (mark == RestoreMark::Unfinished) unfinished = true;
        return mark == RestoreMark::None;
    });
    // A store may have settled some nodes before it published their inputs.
    // Settle them again with all the values in place.
    if (unfinished) finishRestore(nodes);
    for (const auto& edge : feedback_) {
        if (std::ranges::find(nodes, edge) == nodes.end() ||
            std::ranges::find(nodes, edge->producer) == nodes.end()) continue;
        edge->delivered = edge->caughtUp ? edge->producer->publishedValue() : nullptr;
        outputs_[edge->output].lastSeen = edge->delivered;
    }
    return true;
}

inline Engine::StatefulList Engine::walkStatefulNodes() const {
    std::vector<NodePtr> roots;
    roots.reserve(outputs_.size());
    for (const auto& e : outputs_)
        if (e.node) roots.push_back(e.node);

    StatefulList result;
    for (const auto& n : dag::traversal::bfs_upstream(std::move(roots))) {
        if (auto sn = std::dynamic_pointer_cast<IStatefulNode>(n))
            result.push_back(std::move(sn));
    }
    return result;
}

inline std::vector<dag::StatefulNodePtr>
Engine::discoverStatefulNodes() const {
    StatefulListPtr reached;
    {
        const std::lock_guard<std::mutex> lk(discoveryMu_);
        if (!discovered_)
            discovered_ = std::make_shared<const StatefulList>(walkStatefulNodes());
        reached = discovered_;
    }

    std::vector<dag::StatefulNodePtr> result;
    result.reserve(reached->size());
    for (const auto& sn : *reached)
        if (sn->persistState())   // after the lock: this is a node's own code
            result.push_back(sn);
    return result;
}

inline void Engine::checkOrphans() const {
    const SnapshotScope scope(*this, "checkOrphans");
    const auto reached = discoverStatefulNodes();
    std::unordered_set<const IStatefulNode*> seen;
    for (const auto& node : reached) seen.insert(node.get());
    for (const auto& node : dag::detail::statefulNodeRegistry().live()) {
        if (!seen.insert(node.get()).second || !node->persistState()) continue;
        const auto named = std::dynamic_pointer_cast<INode>(node);
        spdlog::warn("Engine::checkOrphans: stateful node '{}' is not reachable from a registered output",
                     named->name());
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Module installation
// ─────────────────────────────────────────────────────────────────────────────

inline void Engine::install(const std::shared_ptr<IComputeModule>& m) {
    refuseInCycle("install");
    modules_.push_back(m);
    m->wire(*this);
}

// ─────────────────────────────────────────────────────────────────────────────
// Source registration
// ─────────────────────────────────────────────────────────────────────────────

inline void Engine::addSource(std::shared_ptr<IFlushable> src) {
    for (const auto& s : sources_)
        if (s->includes(*src)) return;
    src->setWakeHook(makeWakeHook());
    sources_.push_back(std::move(src));
    flushListStale_ = true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Flush list
//
// A source two groups hold, where neither group sees the other, is held twice and cannot be
// refused at registration. So cycle() flushes from a list that holds each source
// once, built by walking sources_ in order.
// ─────────────────────────────────────────────────────────────────────────────

// A source or a group is entered once, at the first place the walk reaches it, which is the place a
// source flushes in. That also ends a walk through a ring of registries.
inline void Engine::expandSource(const std::shared_ptr<IFlushable>& src,
                                 std::unordered_set<const IFlushable*>& seen)
{
    if (!seen.insert(src.get()).second) return;
    const IFlushable::Members* members = src->members();
    if (!members) { flushList_.push_back(src); return; }
    // The group owns its list, so the pointer shares the group's ownership: it cannot outlive it.
    watched_.push_back({std::shared_ptr<const IFlushable::Members>(src, members), members->size()});
    for (const auto& m : *members) expandSource(m, seen);
}

inline void Engine::rebuildFlushList() {
    flushList_.clear();
    watched_.clear();
    std::unordered_set<const IFlushable*> seen;
    for (const auto& s : sources_) expandSource(s, seen);
    flushListStale_ = false;
}

// A size read and a compare for each group, none for each source. With no group it is an empty
// loop, so an engine that registers only plain sources pays nothing for the list.
inline bool Engine::flushListStale() const {
    if (flushListStale_) return true;
    for (const auto& w : watched_)
        if (w.list->size() != w.size) return true;
    return false;
}

template<typename T>
dag::InputPtr<T> Engine::makeInput(
    std::string name, T initial,
    EqualityPolicyPtr eq)
{
    auto inp = dag::Input<T>::make(std::move(name), std::move(initial), std::move(eq));
    inp->setWakeHook(makeWakeHook());
    return inp;
}

// ─────────────────────────────────────────────────────────────────────────────
// Output registration
// ─────────────────────────────────────────────────────────────────────────────

// cycle() walks outputs_ and calls each callback where it is stored, so a registration from a
// callback can reallocate the vector under the std::function that is running, and a functor small
// enough for the function's own buffer then reads freed memory. These calls are
// refused while a cycle is in flight. cycles_ counts a cycle as it begins and timedCycles_ as its
// guard ends it, so they differ from the fetch_add at the top of cycle() to the count in the guard's
// destructor, a throw included. cycle() asks the same question of a step() or run() made inside a
// cycle.
inline bool Engine::cycleInFlight() const {
    return cycles_.load(std::memory_order_relaxed) != timedCycles_;
}

inline void Engine::refuseInCycle(const std::string_view call) const {
    if (cycleInFlight())
        throw std::runtime_error(
            std::string("Engine::").append(call).append("() called during a cycle"));
}

template<typename T>
void Engine::addOutput(NodePtr node, std::function<void(const T&)> cb) {
    addOutput(std::move(node), [cb = std::move(cb)](const ValuePtr& v) {
        cb(get_value<T>(v));
    });
}

inline void Engine::addOutput(
    NodePtr node, std::function<void(const ValuePtr&)> cb)
{
    refuseInCycle("addOutput");
    outputs_.push_back({ std::move(node), nullptr, std::move(cb) });
    // A root the kept walk did not start from. install() and addFeedback() register through here, so
    // this is the one place that resets it.
    {
        const std::lock_guard<std::mutex> lk(discoveryMu_);
        discovered_.reset();
    }
    // Due from the start, so the next cycle reaches the output even when its node is already
    // clean, because an earlier cycle pulled it as another output's input or a caller evaluated
    // it.
    due_.push_back(true);
}

template<typename T>
void Engine::FeedbackTarget<T>::saveState(INodeState& bag) const {
    if constexpr (native) {
        bag["value"] = input->get();
    } else if constexpr (requires(const T& v, const nlohmann::json& j) { nlohmann::json(v); j.get<T>(); }) {
        const auto bytes = nlohmann::json::to_cbor(nlohmann::json(input->get()));
        bag["bytes"] = std::vector<double>(bytes.begin(), bytes.end());
    } else {
        throw std::runtime_error(key + ": feedback value is not serializable");
    }
    bag["pending"] = input->dirty();
    bag["caughtUp"] = delivered && producer && delivered == producer->publishedValue();
}

template<typename T>
void Engine::FeedbackTarget<T>::restoreState(const INodeState& bag) {
    const bool pending = bag["pending"].as<bool>();
    const bool deliveredCurrent = bag["caughtUp"].as<bool>();
    if constexpr (native) {
        staged = make_value(bag["value"].as<T>());
    } else if constexpr (requires(const T& v, const nlohmann::json& j) { nlohmann::json(v); j.get<T>(); }) {
        std::vector<std::uint8_t> bytes;
        for (const double x : bag["bytes"].as<std::vector<double>>()) {
            if (!(x >= 0. && x <= 255.) || x != std::trunc(x))
                throw std::runtime_error(key + ": invalid feedback byte");
            bytes.push_back(static_cast<std::uint8_t>(x));
        }
        try {
            staged = make_value(nlohmann::json::from_cbor(bytes).get<T>());
        } catch (const nlohmann::json::exception& e) {
            throw std::runtime_error(key + ": invalid feedback value: " + e.what());
        }
    } else {
        throw std::runtime_error(key + ": feedback value is not serializable");
    }
    wasPending = pending;
    caughtUp = deliveredCurrent;
    mark = RestoreMark::Unfinished;
}

template<typename T>
void Engine::FeedbackTarget<T>::publishRestored() {
    if (!staged) return;
    input->restoreFeedback(std::move(staged), wasPending);
    mark = RestoreMark::Finished;
}

inline RestoreMark Engine::FeedbackState::takeRestoreMark() {
    return std::exchange(mark, RestoreMark::None);
}

template<typename T>
void Engine::addFeedback(NodePtr node, dag::InputPtr<T> input) {
    refuseInCycle("addFeedback");
    auto edge = std::make_shared<FeedbackTarget<T>>();
    const auto source = node->name();
    edge->key = "@feedback/" + std::to_string(source.size()) + ":" + source + input->name();
    edge->producer = std::dynamic_pointer_cast<IStatefulNode>(node);
    edge->input = std::move(input);
    edge->output = outputs_.size();
    addOutput(std::move(node), [edge](const ValuePtr& v) {
        edge->input->set(get_value<T>(v));
        edge->delivered = v;
    });
    feedback_.push_back(std::move(edge));
}

// ─────────────────────────────────────────────────────────────────────────────
// Run control
// ─────────────────────────────────────────────────────────────────────────────

inline void Engine::run() {
    if (!wake_->beginRun())
        throw std::runtime_error("Engine::run() called while already running");

    // A node or callback that throws ends the run, and its exception leaves through here. Clear
    // the run flag on every exit, or no later run() could start. This comes after the check: a
    // run() refused there must leave the flag of the run already going alone.
    struct ClearOnExit {
        WakeState& wake;
        ~ClearOnExit() { wake.endRun(); }
    };
    const ClearOnExit clearRunning{*wake_};

    if (!wake_->running()) {
        const std::lock_guard<std::recursive_mutex> cycleLock(cycleMu_);
        if (cycleInFlight()) throwNestedCycle();
        if (snapshotInFlight_)
            throw std::runtime_error("Engine::step() or Engine::run() called during a snapshot");
        return;
    }

    // Initial cycle: flush any already-pending data, deliver starting values.
    cycle();

    while (wake_->running() && wake_->waitForWork()) cycle();
}

inline void Engine::stop() { wake_->requestStop(); }

inline void Engine::poke() { wake_->signalWork(); }

inline void Engine::step() { cycle(); }

// ─────────────────────────────────────────────────────────────────────────────
// Graph inspection
// ─────────────────────────────────────────────────────────────────────────────

inline std::vector<std::shared_ptr<const INode>> Engine::outputNodes() const {
    std::vector<std::shared_ptr<const INode>> result;
    result.reserve(outputs_.size());
    for (const auto& e : outputs_) result.push_back(e.node);
    return result;
}

// ─────────────────────────────────────────────────────────────────────────────
// Stats
// ─────────────────────────────────────────────────────────────────────────────

inline uint64_t Engine::cycleCount()     const { return cycles_.load(std::memory_order_relaxed); }
inline uint64_t Engine::callbacksFired() const { return callbacks_.load(std::memory_order_relaxed); }

inline double Engine::lastCycleUs() const {
    return static_cast<double>(lastCycleNs_.load(std::memory_order_relaxed)) / 1'000.0;
}
inline double Engine::meanCycleUs() const {
    return meanCycleNs_.load(std::memory_order_relaxed) / 1'000.0;
}
inline double Engine::minCycleUs() const {
    const uint64_t ns = minCycleNs_.load(std::memory_order_relaxed);
    return (ns == std::numeric_limits<uint64_t>::max())
        ? 0.0 : static_cast<double>(ns) / 1'000.0;
}
inline double Engine::maxCycleUs() const {
    return static_cast<double>(maxCycleNs_.load(std::memory_order_relaxed)) / 1'000.0;
}
inline double Engine::rollingMeanCycleUs() const {
    return rollingCycles_.meanUs();
}

// ─────────────────────────────────────────────────────────────────────────────
// Cross-thread reads
// ─────────────────────────────────────────────────────────────────────────────

inline CycleSeqLockPtr Engine::cycleSeqLock() const { return cycleSeqLock_; }

// ─────────────────────────────────────────────────────────────────────────────
// Internal cycle
// ─────────────────────────────────────────────────────────────────────────────

[[noreturn]] inline void Engine::throwNestedCycle() {
    throw std::runtime_error("Engine::step() or Engine::run() called during a cycle");
}

inline void Engine::cycle() {
    const std::lock_guard<std::recursive_mutex> cycleLock(cycleMu_);
    // A step() or run() made inside a cycle would flush every source a second
    // time, which drops an AsyncQueue's batch, and open a second scope on the lock: while it lasts a
    // reader on another thread sees no cycle open, and its end clears the record of the cycle's
    // thread, so a read from the callback waits for ever. Refuse before the scope, the count and the
    // guard, so a refused call begins nothing. The throw is out of line: the check is two loads, a
    // compare and a branch.
    if (cycleInFlight()) throwNestedCycle();
    if (snapshotInFlight_)
        throw std::runtime_error("Engine::step() or Engine::run() called during a snapshot");
    const CycleSeqLock::WriteScope writeScope(*cycleSeqLock_);
    cycles_.fetch_add(1, std::memory_order_relaxed);

    // Times the cycle on every exit, a throw included, so every cycle that ends is timed, counted
    // beside its duration, and in the mean it publishes. Declared after writeScope, so it is
    // destroyed first and records while a CycleSeqLock reader still sees the cycle open. It records
    // in its own destructor: Apple Clang does not inline a member function called from there, which
    // slows bench_hot_path's idle-queues row by 3%. It divides first and stores the mean last: stored
    // before rollingCycles_.record(), the mean costs the benchmark's rows 1% to 3%.
    struct TimeOnExit {
        Engine&                                     engine;
        const std::chrono::steady_clock::time_point started;
        // record() cannot throw. It evicts only when the window is full, so the buffer is not empty and front() does
        // not throw, and the buffer holds a slot more than the window, so the push that follows never finds it full
        // (RollingCycleWindow.RecordNeverThrowsHoweverManyAreRecorded holds both). The slot is there for every window
        // the constructor accepts: it refuses SIZE_MAX, for which the count wraps to 0. clang-tidy follows the call
        // into RingBuffer's checked front() and push_back(), which throw on an empty and on a full buffer, and cannot
        // see that. A destructor that threw would terminate, so the finding is worth a comment, not a rewrite.
        // NOLINTNEXTLINE(bugprone-exception-escape)
        ~TimeOnExit() {
            const auto ns = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - started).count());
            engine.lastCycleNs_.store(ns, std::memory_order_relaxed);
            engine.totalCycleNs_ += ns;
            ++engine.timedCycles_;
            const double mean = static_cast<double>(engine.totalCycleNs_)
                                    / static_cast<double>(engine.timedCycles_);
            if (ns < engine.minCycleNs_.load(std::memory_order_relaxed))
                engine.minCycleNs_.store(ns, std::memory_order_relaxed);
            if (ns > engine.maxCycleNs_.load(std::memory_order_relaxed))
                engine.maxCycleNs_.store(ns, std::memory_order_relaxed);
            engine.rollingCycles_.record(ns);
            engine.meanCycleNs_.store(mean, std::memory_order_relaxed);
        }
    };
    const TimeOnExit timeCycle{*this, std::chrono::steady_clock::now()};

    // 1. Flush all sources — the only point where feed-thread data enters
    //    the DAG.  Invalidations propagate forward synchronously from here.
    //    Each source is flushed once, from the list of the sources and groups
    //    the engine holds, rebuilt first if a source was
    //    added since the last cycle or a group grew.
    if (flushListStale()) rebuildFlushList();
    for (auto& s : flushList_) s->flush();

    // 2. Mark each output whose node is dirty as due, before any eval() call
    //    clears the flags.  ComputeNode::eval() recursively calls eval() on
    //    its inputs, which clears those inputs' dirty flags as a side effect.
    //    Without this pass, a leaf node (AsyncInput, Input) registered after
    //    a downstream ComputeNode would read clean by the time the engine
    //    reaches it, and its callback would never fire.
    //
    //    Mark, never overwrite: an output stays due until step 3 reaches it.
    //    A node or a callback that throws out of step 3 leaves the outputs
    //    after it due.  One that an earlier output pulled clean reads clean
    //    here, and overwritten, its callback would miss the value its node
    //    holds until that value moved again.  A cycle that does not throw
    //    clears every entry, so the next starts with none due but the outputs
    //    registered since.
    for (std::size_t i = 0; i < outputs_.size(); ++i)
        if (outputs_[i].node->dirty()) due_[i] = true;

    // 3. Evaluate the due outputs and fire their callbacks.
    for (std::size_t i = 0; i < outputs_.size(); ++i) {
        if (!due_[i]) continue;                   // fast path: nothing to do

        ValuePtr val = outputs_[i].node->eval(ctx_);

        // Reached.  Cleared after eval(), so an output whose node throws
        // stays due, whatever state the throw left the node in.  Cleared
        // before the callback, which has had the value once it is called:
        // lastSeen holds it, and a callback that throws is not offered it
        // again, only the next one.
        due_[i] = false;

        // Pointer identity: if cached_ didn't change (equality policy
        // said equal), the node returns the same pointer it held before.
        // A new output is due and its lastSeen is null, so every output
        // fires once, on the first cycle after it is registered.
        if (val != outputs_[i].lastSeen) {
            outputs_[i].lastSeen = val;
            callbacks_.fetch_add(1, std::memory_order_relaxed);
            outputs_[i].callback(val);
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Wake hook factory
//
// Returns a cheap callable that sets the work flag and signals the cv. A feed
// thread may call it: it holds the wake state's mutex only to set the flag.
//
// The hook holds the wake state, not the Engine. A source keeps its hook, and
// whatever else holds the source can post() after the Engine is gone, or be
// between its push and its call to the hook when the Engine is destroyed
// (AsyncQueue::post() calls the hook once it has released its own lock). A hook
// that captured `this` would lock a destroyed mutex then. This
// one locks a mutex that is still there, sets a flag nobody reads, and returns.
// ─────────────────────────────────────────────────────────────────────────────

inline std::function<void()> Engine::makeWakeHook() {
    return [wake = wake_] { wake->signalWork(); };
}

} // namespace dag::async
