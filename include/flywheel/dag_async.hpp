// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_async.hpp — async input nodes, feed plumbing, and engine-ready wake hooks
//
// Thread model
// ────────────
// Feed threads call post() — it holds the staging lock only to stage the value.
// Eval thread  calls flush() — applies staged value, does DAG invalidation.
// Engine       sleeps on a condition variable, woken by a hook fired in post().
//
// The wake hook is how a post reaches the Engine's loop. Engine::addSource()
// installs it; by hand it is:
//   input->setWakeHook([&engine]{ engine.poke(); });
//
// Contents
// ────────
//  IFlushable       — interface for sources the eval thread must drain
//  AsyncInput<T>    — "latest wins" thread-safe input node
//  AsyncQueue<T>    — FIFO; eval() yields std::vector<T> (each flush's batch)
//  FeedRegistry     — an IFlushable that groups sources; hands on the wake hook
//  TickLoop         — fixed-rate loop for use without the Engine

#include "dag.hpp"
#include <cstddef>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <deque>
#include <atomic>
#include <thread>
#include <chrono>
#include <functional>
#include <condition_variable>
#include <typeinfo>

namespace dag::async {

// ─────────────────────────────────────────────────────────────────────────────
// IFlushable — anything the eval thread must drain before pulling the graph.
//
// The engine flushes a source once per cycle, however many groups hold it. A
// second flush in a cycle finds nothing staged, and an AsyncQueue then rebinds
// its value to [] before any node has read the batch the first flush made.
// Two things keep it so:
//
//   - The engine and a registry hold a source once, and includes() is how they
//     tell they already do. That keeps a plain repeat out of all() and
//     pendingCount(), and its wake hook from going in twice. It sees only what
//     one holder holds.
//   - The engine flushes from a list it builds out of the sources and groups it
//     holds, with each source listed once. members() is how a
//     group lets it see inside, and the list closes what includes() cannot: a
//     source in two groups that cannot see each other.
// ─────────────────────────────────────────────────────────────────────────────
class IFlushable {
public:
    using Members = std::vector<std::shared_ptr<IFlushable>>;

    virtual ~IFlushable() = default;

    /// Drain staged data on the eval thread. Returns values applied (0 = nothing new).
    virtual std::size_t flush() = 0;

    /// Values waiting to be flushed right now.
    virtual std::size_t pendingCount() const = 0;

    virtual std::string name() const = 0;

    /// Register the wake hook that post() invokes to signal pending work. Called before any thread
    /// posts, once for each holder: a source that two registries hold gets the engine's hook from
    /// each. It runs on the feed thread, outside the staging lock, so it must be cheap.
    virtual void setWakeHook(std::function<void()> hook) = 0;

    /// True when flushing this source also flushes `src`: this source itself or, for a source that
    /// flushes others, one of them. A group of your own overrides it, so that the engine and a
    /// registry see through it as they do through a FeedRegistry.
    virtual bool includes(const IFlushable& src) const { return this == &src; }

    /// The sources this one flushes, in the order it flushes them, when its flush() does no more than
    /// that. Null, the default, is a source that flushes no others, or a group that cannot promise so:
    /// either is flushed through its flush().
    ///
    /// The engine flushes a group that returns a list by flushing the members itself, once each
    /// however many groups hold them, and does not call the group's flush(). So the group promises
    /// that its flush() does no more than flush that list in order, that the list only grows, and
    /// that it stays at one address for the life of the group.
    virtual const Members* members() const { return nullptr; }
};

// ─────────────────────────────────────────────────────────────────────────────
// AsyncInput<T>  —  "latest wins" thread-safe input node.
//
// post()  — feed thread: stage a value. If one already exists it is overwritten.
// flush() — eval thread: apply staged value, propagate DAG invalidation.
//
// The wake hook is called at the end of post(), outside the staging lock,
// so the engine can react to the new data without lock contention.
//
// Staging storage is recycled, not reallocated
// ─────────────────────────────────────────────
// A high-rate stream can post on nearly every engine cycle, and a feed that
// merges deltas posts an lvalue it keeps for the next merge. So neither side of
// the handover may throw storage away:
//
//   post() takes const T& and copy-ASSIGNS into pending_, which is a live T
//   rather than a disengaged optional. A vector's copy-assign reuses the
//   destination buffer whenever its capacity suffices, so for a value whose
//   vectors keep their size from one update to the next — the common case for
//   a fixed-depth snapshot — that is no allocation at all.
//
//   flush() SWAPS pending_ with staged_ rather than moving it out. staged_ hands
//   its buffers back to pending_ for the next post() to copy into, and hands its
//   contents to ValueSlot::emit(const T&), which copy-assigns them into the
//   recycled TypedValue for the same reason.
//
// Capacity therefore cycles between pending_, staged_ and the two slot buffers,
// and once warm the whole path allocates nothing. post() copies under the
// staging lock, a small memcpy for a value whose vectors keep their size, where
// a move-out would cost an allocation and a free per vector.
//
// T must be default-constructible and copy-assignable — pending_ and staged_ are
// plain members, not optionals.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class AsyncInput
    : public NodeBase
    , public IFlushable
    , public std::enable_shared_from_this<AsyncInput<T>>
{
public:
    static std::shared_ptr<AsyncInput<T>> make(
        std::string name, T initial = T{},
        EqualityPolicyPtr eq = nullptr);

    // ── Feed-thread API ──────────────────────────────────────────────────────
    /// Stage a value for the next flush. Copy-assigns into storage this node
    /// retains, so a T with heap members costs no allocation once warm.
    void post(const T& val);

    // ── Eval-thread API ──────────────────────────────────────────────────────
    std::size_t flush() override;
    std::size_t pendingCount() const override;
    std::size_t skippedCount() const;
    void setWakeHook(std::function<void()> hook) override;
    const T& current() const;

    // ── INode ────────────────────────────────────────────────────────────────
    ValuePtr eval(EvalContext&) override;
    std::string name() const override;
    std::vector<NodePtr> inputs() const override;
    NodeKind kind() const override { return NodeKind::AsyncInput; }
    ValuePtr heldValue() const override { return heldUnpulled() ? nullptr : value_; }

private:
    AsyncInput(std::string n, T initial, EqualityPolicyPtr eq);

    std::string name_;
    ValuePtr value_;
    EqualityPolicyPtr eq_;

    mutable std::mutex mutex_;
    T pending_{};                      // storage retained across posts; capacity recycled
    bool hasPending_ = false;          // pending_ holds a value flush() has not taken yet
    std::size_t skipped_ = 0;
    std::function<void()> wakeHook_;   // set once; safe to read without lock thereafter
    T staged_{};                       // flush() only — swapped with pending_ under the lock
    ValueSlot<T> slot_;                // flush() only — eval thread, never post()
};

template<typename T>
using InputPtr = std::shared_ptr<AsyncInput<T>>;

// ─────────────────────────────────────────────────────────────────────────────
// AsyncQueue<T>  —  FIFO; flush delivers the queued values in arrival order.
//
// eval() returns std::vector<T> — the batch of values posted since the last
// flush, or [] when there were none. Downstream ComputeNodes declare their input
// type as std::vector<T> and receive the whole batch each cycle. A queue holds at
// most maxQueueSize values: a post to a full queue drops the oldest, which
// droppedCount() counts. maxQueueSize must be at least 1: make() throws
// std::invalid_argument for 0.
//
// An idle flush reads a flag and takes no lock
// ────────────────────────────────────────────
// The engine flushes every queue every cycle, and most cycles find nothing queued,
// so flush() is two paths, and the first is the short one:
//
//   post() and the arrival path write arrivals_ with the lock held, so it is true
//   exactly when queue_ holds values. flush() reads it with no lock. A flush that
//   finds it clear points value_ at the one shared [] batch and returns 0. Where
//   value_ is bound to it already, which is every idle flush but the first after a
//   delivery, that is a byte load and a compare, with no lock, no frame and no call.
//
//   A flush that finds it set tail-calls deliverArrivals(), out of line. It swaps
//   queue_ out under the lock, builds the batch, publishes it, and dirties and
//   invalidates downstream. The registers that takes are saved by it, not by an
//   idle flush.
//
// A relaxed load is enough, because the flag publishes no data: a flush that finds
// it set takes the lock before it reads queue_, and one that finds it clear reads
// nothing a poster wrote. A post that happens before a flush, in program order or
// ordered by a join, a future or the wake hook's signal, is seen by it. A post that
// races a flush lands before the flush reads the flag or after: a value the flush
// misses stays queued with the flag set, and post() calls the wake hook once it has
// stored it, so a running engine takes the next cycle without another post.
//
// bench_hot_path prices the paths: idle-queues is the first, and the opt-in
// queue-arrivals row the second.
// ─────────────────────────────────────────────────────────────────────────────
template<typename T>
class AsyncQueue
    : public NodeBase
    , public IFlushable
    , public std::enable_shared_from_this<AsyncQueue<T>>
{
public:
    static std::shared_ptr<AsyncQueue<T>> make(
        std::string name, std::size_t maxQueueSize = 4096);

    void post(T val);

    std::size_t flush() override;
    std::size_t pendingCount() const override;
    std::size_t droppedCount() const;
    void setWakeHook(std::function<void()> hook) override;

    ValuePtr eval(EvalContext&) override;
    std::string name() const override;
    std::vector<NodePtr> inputs() const override;
    NodeKind kind() const override { return NodeKind::AsyncQueue; }
    ValuePtr heldValue() const override { return heldUnpulled() ? nullptr : value_; }
    bool givenSince(const ValuePtr& held) const override {
        return value_ != held && !get_value<std::vector<T>>(value_).empty();
    }

private:
    explicit AsyncQueue(std::string n, std::size_t maxSz);

    /// flush()'s arrival path: the swap, the batch, its publication and the
    /// invalidation of downstream. Out of line ([[gnu::noinline]]), so that the
    /// registers it needs are saved by it, and not by a flush() that finds nothing.
    [[gnu::noinline]] std::size_t deliverArrivals();

    std::string name_;
    ValuePtr value_;                                // holds std::vector<T>
    ValuePtr emptyValue_;                           // the one [] value; flush() rebinds value_ to it
    // True exactly when queue_ is not empty. post() and deliverArrivals() write it
    // with mutex_ held, and flush() reads it without, so a flush that finds it clear
    // takes no lock.
    std::atomic<bool> arrivals_{false};
    static_assert(std::atomic<bool>::is_always_lock_free,
        "AsyncQueue: flush() reads arrivals_ to avoid taking a lock, so the read must not be one");
    mutable std::mutex mutex_;
    std::deque<T> queue_;
    std::deque<T> drain_;                           // deliverArrivals() only — eval thread, never post();
                                                    // swapped with queue_, so its blocks are recycled
    std::size_t maxSize_;
    std::size_t dropped_ = 0;
    std::function<void()> wakeHook_;
};

template<typename T>
using QueuePtr = std::shared_ptr<AsyncQueue<T>>;

// ─────────────────────────────────────────────────────────────────────────────
// FeedRegistry — groups IFlushable sources, and is one itself.
//
// An Engine takes a registry through addSource() like any other source and
// flushes every member each cycle, in the order it was added. A member added
// after that call is flushed too, in the registry's place in the engine's order.
// The engine does it through members(), not flush(), so that a member held
// elsewhere too is flushed once (below). setWakeHook() on the registry reaches
// every member, present and future, so the engine installs its hook once. A
// registry may itself be a member of another.
//
// A registry holds a source once: add() ignores one the registry already
// includes, directly or inside a member registry, and does not install its wake
// hook again. The check sees only this registry. A source that another registry
// holds, or that the engine flushes outside this one, is held again, and the
// engine flushes it once all the same: it lists each source once, at the first
// place it reaches it. setWakeHook() reaches such a source
// once for each registry that holds it. A registry flushed on its own, outside
// an engine, flushes each member as it holds it, so a source that it and one of
// its member registries both hold is flushed twice there.
//
// add() and flush() share the member list: call add() on the thread that
// flushes, never from another thread while the engine runs and never from a
// member's own flush(). A new member must not be posted to from another thread
// before add() returns, because add() installs its wake hook, which must be set
// before any thread posts (IFlushable::setWakeHook()).
// ─────────────────────────────────────────────────────────────────────────────
class FeedRegistry : public IFlushable {
public:
    /// Add a member. It is flushed after the members already here, and it gets
    /// the wake hook the registry holds, if any. A source the registry already
    /// includes is ignored.
    void add(std::shared_ptr<IFlushable> input);

    // ── IFlushable ────────────────────────────────────────────────────────────
    /// Flush every member, in the order added. Returns the total they applied.
    std::size_t flush() override;
    /// The members' pending counts, summed.
    std::size_t pendingCount() const override;
    std::string name() const override;
    void setWakeHook(std::function<void()> hook) override;
    /// This registry, or a member that includes `src`, at any depth.
    bool includes(const IFlushable& src) const override;
    /// The members, when this is a FeedRegistry itself. A class derived from it may override
    /// flush(), so this answers null for one, and it overrides members() to be seen through.
    const Members* members() const override;

    /// True when any member has values waiting: pendingCount() > 0, without
    /// summing the rest once one is found.
    bool hasPending() const;
    const Members& all() const;

private:
    Members inputs_;
    std::function<void()> wakeHook_;
};

// ─────────────────────────────────────────────────────────────────────────────
// TickLoop — runs a callback at a fixed rate on its own thread, for use without
// the Engine, where event-driven wake-up is not needed.
// ─────────────────────────────────────────────────────────────────────────────
class TickLoop {
public:
    using Callback = std::function<void()>;
    using Duration = std::chrono::milliseconds;

    explicit TickLoop(Duration interval, Callback cb);
    ~TickLoop();

    void start();
    void stop();
    bool running() const;

private:
    Duration interval_;
    Callback cb_;
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace dag::async

#include "dag_async.inl"
