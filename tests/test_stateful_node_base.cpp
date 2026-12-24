// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// test_stateful_node_base.cpp — Unit tests for StatefulNodeBase scaffolding
//
// Uses a toy SumNode (running sum) to exercise the base independently of any
// real time-series node.

#include <gtest/gtest.h>
#include <vector>
#include "flywheel/dag.hpp"
#include "flywheel/dag_timeseries.hpp"
#include "flywheel/dag_state_store.hpp"
#include "flywheel/dag_memoize.hpp"
#include "flywheel/dag_replay.hpp"
#include "test_nodes.hpp"

using namespace dag;
using namespace dag::ts;

// ─────────────────────────────────────────────────────────────────────────────
// Toy node: running sum of all inputs seen so far.
// ─────────────────────────────────────────────────────────────────────────────
struct SumNodeState { double sum = 0.0; };

template<bool GivesValue>
class TestSum : public StatefulNodeBase<TestSum<GivesValue>, double, double, SumNodeState> {
public:
    using State = SumNodeState;

    static std::shared_ptr<TestSum> make(std::string name, NodePtr upstream,
                                         EqualityPolicyPtr eq = nullptr) {
        auto self = std::shared_ptr<TestSum>(
            new TestSum(std::move(name), std::move(upstream), std::move(eq)));
        wire(self, self->inputs());
        return self;
    }

    double doCompute(const double& x, State& s) {
        s.sum += x;
        return s.sum;
    }

    void doSaveState(INodeState& s, const State& st) const {
        s["sum"] = st.sum;
    }

    void doRestoreState(const INodeState& s, State& st) {
        st.sum = s["sum"].as<double>();
    }

    std::optional<double> doRestoredValue(const State& st) const requires GivesValue {
        return st.sum;
    }

private:
    TestSum(std::string n, NodePtr up, EqualityPolicyPtr eq)
        : StatefulNodeBase<TestSum, double, double, SumNodeState>(
              std::move(n), std::move(up), std::move(eq))
    {}
};
using SumNode = TestSum<false>;

// ─────────────────────────────────────────────────────────────────────────────
// Helper: push a value through the DAG and return the sum node's output.
// ─────────────────────────────────────────────────────────────────────────────
static double evalSum(const std::shared_ptr<Input<double>>& inp,
                      const std::shared_ptr<SumNode>& node,
                      double value)
{
    inp->set(value);
    EvalContext ctx;
    return get_value<double>(node->eval(ctx));
}

// ─────────────────────────────────────────────────────────────────────────────
// Restore into a different branch so the first pull has to distinguish a
// delivery from the work of initializing that branch.
static InMemoryStateStore sumSnapshot() {
    auto x = Input<double>::make("x", 1.0);
    auto sum = RollingSumNode::make("restored", x, 8);
    EvalContext ctx;
    for (double n : {1., 2., 3.}) {
        x->set(n);
        sum->eval(ctx);
    }
    InMemoryStateStore store;
    store.save({sum});
    return store;
}

TEST(StatefulNodeBase, EitherSourceOfANewBranchCanGiveTheFirstSample) {
    auto store = sumSnapshot();
    for (int changed : {0, 1, 2}) {
        auto x = Input<double>::make("x", 1.);
        auto y = Input<double>::make("y", 2.);
        auto add = ComputeNode<double, double, double>::make(
            "add", {x, y}, [](double a, double b) { return a + b; });
        auto sum = RollingSumNode::make("restored", add, 8);
        ASSERT_TRUE(store.restore({sum}));
        if (changed == 1) x->set(10.);
        if (changed == 2) y->set(10.);
        EvalContext ctx;
        EXPECT_EQ(get_value<double>(sum->eval(ctx)), changed == 0 ? 6. : changed == 1 ? 18. : 17.);
        EXPECT_EQ(sum->filled(), changed == 0 ? 3U : 4U);
    }
}

TEST(StatefulNodeBase, ZeroInputComputationsDistinguishStartupFromALaterDelivery) {
    auto store = sumSnapshot();
    for (int kind = 0; kind != 4; ++kind) {
        for (int scenario = 0; scenario != 6; ++scenario) {
            SCOPED_TRACE(::testing::Message() << kind << ":" << scenario);
            double factor = 2.;
            auto read = [&factor] { return factor; };
            NodePtr k;
            if (kind == 0) k = ComputeNode<double>::make("k", {}, read);
            if (kind == 1) k = InPlaceComputeNode<double>::make("k", {}, [&](double& v) { v = read(); });
            if (kind == 2) {
                MemoizedComputeNode<double>::clearCache();
                k = MemoizedComputeNode<double>::make("k", {}, read);
            }
            if (kind == 3) k = TweakableComputeNode<double>::make("k", {}, read);
            auto x = Input<double>::make("x", 3.);
            auto product = ComputeNode<double, double, double>::make(
                "product", {x, k}, [](double a, double b) { return a * b; });
            auto sum = RollingSumNode::make("restored", product, 8);
            EvalContext ctx;
            if (scenario != 0) k->eval(ctx);
            if (scenario == 2) k->invalidate();
            ASSERT_TRUE(store.restore({sum}));
            if (scenario == 3) k->invalidate();
            if (scenario == 5) { factor = 4.; MemoizedComputeNode<double>::clearCache(); }
            EvalContext pull;
            pull.forceRecompute = scenario >= 4;
            k->eval(pull); // another output runs first
            const bool sampled = scenario == 2 || scenario == 3 || scenario == 5;
            EXPECT_EQ(get_value<double>(sum->eval(ctx)), sampled ? 6. + 3. * factor : 6.);
            EXPECT_EQ(sum->filled(), sampled ? 4U : 3U);
        }
    }
}

TEST(StatefulNodeBase, AReplayCycleOnlySamplesSourcesWithADelivery) {
    using namespace dag::async;
    auto store = sumSnapshot();
    for (bool firstCycleDelivers : {false, true}) {
        const unsigned seq = firstCycleDelivers ? 1 : 2;
        auto clock = ReplayCoordinator::make({{1, 1}, {2, 2}}, 0);
        auto x = ReplayInput<double>::make("x", {{seq, 10.}}, clock);
        auto q = ReplayQueue<double>::make("q", {{seq, {4., 6.}}}, clock);
        auto total = ComputeNode<double, std::vector<double>>::make(
            "batch", {q}, [](const auto& batch) {
                double result = 0.;
                for (auto v : batch) result += v;
                return result;
            });
        auto a = RollingSumNode::make("restored", x, 8);
        auto b = RollingSumNode::make("restored", total, 8);
        ASSERT_TRUE(store.restore({a}));
        ASSERT_TRUE(store.restore({b}));
        EvalContext ctx;
        for (unsigned cycle = 1; cycle <= 2; ++cycle) {
            clock->flush();
            x->flush();
            q->flush();
            for (const auto& sum : {a, b}) {
                EXPECT_EQ(get_value<double>(sum->eval(ctx)), cycle < seq ? 6. : 16.);
                EXPECT_EQ(sum->filled(), cycle < seq ? 3U : 4U);
            }
        }
    }
}

TEST(StatefulNodeBase, AnOpaqueLeafOrAForcedPullCountsAsASample) {
    auto store = sumSnapshot();
    EvalContext ctx;
    auto opaque = RollingSumNode::make("restored", test_nodes::AlwaysFiring::make(2.), 8);
    ASSERT_TRUE(store.restore({opaque}));
    EXPECT_EQ(get_value<double>(opaque->eval(ctx)), 8.);
    auto x = Input<double>::make("x", 2.);
    auto forced = RollingSumNode::make("restored", x, 8);
    ASSERT_TRUE(store.restore({forced}));
    ctx.forceRecompute = true;
    EXPECT_EQ(get_value<double>(forced->eval(ctx)), 8.);
}

TEST(StatefulNodeBase, PendingDeliveryBeforeRestoreIsNotLostBehindANewBranch) {
    auto store = sumSnapshot();
    for (bool pending : {false, true}) {
        EvalContext ctx;
        auto x = Input<double>::make("x", 4.);
        x->eval(ctx);
        auto twice = ComputeNode<double, double>::make("twice", {x}, [](double v) { return 2. * v; });
        auto sum = RollingSumNode::make("restored", twice, 8);
        if (pending) x->set(5.);
        ASSERT_TRUE(store.restore({sum}));
        EXPECT_EQ(get_value<double>(sum->eval(ctx)), pending ? 16. : 6.);
        EXPECT_EQ(sum->filled(), pending ? 4U : 3U);
    }
}

TEST(StatefulNodeBase, AnIdleQueueFlushIsNotASampleEvenWhenItClearsAnOldBatch) {
    auto store = sumSnapshot();
    for (bool post : {false, true}) {
        EvalContext ctx;
        auto q = dag::async::AsyncQueue<double>::make("queue");
        q->post(4.);
        q->flush();
        q->eval(ctx);
        auto batch = ComputeNode<double, std::vector<double>>::make(
            "first", {q}, [](const auto& items) { return items.empty() ? 0. : items.front(); });
        auto sum = RollingSumNode::make("restored", batch, 8);
        ASSERT_TRUE(store.restore({sum}));
        if (post) q->post(10.);
        q->flush();
        EXPECT_EQ(get_value<double>(sum->eval(ctx)), post ? 16. : 6.);
        EXPECT_EQ(sum->filled(), post ? 4U : 3U);
    }
}

// doSample() — a node that can find no sample in the value it pulled
// ─────────────────────────────────────────────────────────────────────────────
namespace {

/// A running sum that takes no sample below zero.
class NonNegativeSum : public StatefulNodeBase<NonNegativeSum, double, double, SumNodeState> {
public:
    using State = SumNodeState;

    static std::shared_ptr<NonNegativeSum> make(std::string name, NodePtr upstream) {
        auto self = std::shared_ptr<NonNegativeSum>(
            new NonNegativeSum(std::move(name), std::move(upstream)));
        wire(self, self->inputs());
        return self;
    }

    const double* doSample(const ValuePtr& pulled) const {
        const double& x = get_value<double>(pulled);
        return x < 0.0 ? nullptr : &x;
    }
    double doCompute(const double& x, State& s) {
        ++computes;
        s.sum += x;
        return s.sum;
    }
    void doSaveState(INodeState& s, const State& st) const { s["sum"] = st.sum; }
    void doRestoreState(const INodeState& s, State& st) { st.sum = s["sum"].as<double>(); }

    int computes = 0;

private:
    NonNegativeSum(std::string n, NodePtr up)
        : StatefulNodeBase<NonNegativeSum, double, double, SumNodeState>(
              std::move(n), std::move(up)) {}
};

/// Counts the "changed" invalidations a node sends.
class Listener : public NodeBase {
public:
    ValuePtr eval(EvalContext&) override { markClean(); return nullptr; }
    std::string name() const override { return "listener"; }
    std::vector<NodePtr> inputs() const override { return {}; }
    NodeKind kind() const override { return NodeKind::Compute; }
    int heard = 0;

private:
    void propagate(Dirtiness incoming) override {
        if (incoming == Dirtiness::Dirty) ++heard;
    }
};

}  // namespace

// An evaluation that finds no sample calls no doCompute(), leaves the state and
// the published value as they were, tells nobody and ends clean. The next
// sample is taken as usual.
TEST(StatefulNodeBase, AnEvaluationWithNoSampleKeepsStateAndValueAndEndsClean) {
    auto inp  = Input<double>::make("inp", 0.0, std::make_shared<AlwaysChangedPolicy>());
    auto node = NonNegativeSum::make("sum", inp);
    auto listener = std::make_shared<Listener>();
    node->addDownstream(listener);
    EvalContext ctx;

    inp->set(3.0);
    const ValuePtr first = node->eval(ctx);
    EXPECT_EQ(get_value<double>(first), 3.0);
    EXPECT_EQ(listener->heard, 1);

    inp->set(-1.0);
    EXPECT_TRUE(node->dirty());
    const ValuePtr held = node->eval(ctx);
    EXPECT_EQ(held, first) << "the published value must be the same one";
    EXPECT_EQ(node->computes, 1);
    EXPECT_EQ(listener->heard, 1);
    EXPECT_FALSE(node->dirty());

    inp->set(2.0);
    const ValuePtr next = node->eval(ctx);
    EXPECT_EQ(get_value<double>(next), 5.0);
    EXPECT_EQ(node->computes, 2);
    EXPECT_EQ(listener->heard, 2);
}

// A node that has published nothing must still hand a value to whoever pulls
// it: Out{}, published once. Its state has taken nothing.
TEST(StatefulNodeBase, ANodeWithNoSampleYetPublishesTheEmptyValueOnce) {
    auto inp  = Input<double>::make("inp", -1.0, std::make_shared<AlwaysChangedPolicy>());
    auto node = NonNegativeSum::make("sum", inp);
    auto listener = std::make_shared<Listener>();
    node->addDownstream(listener);
    EvalContext ctx;

    const ValuePtr empty = node->eval(ctx);
    ASSERT_TRUE(empty);
    EXPECT_EQ(get_value<double>(empty), 0.0);
    EXPECT_EQ(listener->heard, 1);
    EXPECT_FALSE(node->dirty());

    inp->set(-2.0);
    EXPECT_EQ(node->eval(ctx), empty);
    EXPECT_EQ(listener->heard, 1);
    EXPECT_EQ(node->computes, 0);

    inp->set(4.0);
    const ValuePtr first = node->eval(ctx);
    EXPECT_EQ(get_value<double>(first), 4.0);
    EXPECT_EQ(node->computes, 1);
}

// A restored node whose first evaluation finds no sample goes on holding the
// restored state.
TEST(StatefulNodeBase, ARestoredNodeThatFindsNoSampleKeepsItsRestoredState) {
    auto old   = Input<double>::make("old", 6.0);
    auto saved = NonNegativeSum::make("sum", old);
    EvalContext ctx;
    saved->eval(ctx);
    InMemoryStateStore store;
    store.save({saved});

    auto fresh = Input<double>::make("fresh", -1.0, std::make_shared<AlwaysChangedPolicy>());
    auto node  = NonNegativeSum::make("sum", fresh);
    ASSERT_TRUE(store.restore({node}));
    node->eval(ctx);
    EXPECT_EQ(node->computes, 0);
    fresh->set(-3.0);
    node->eval(ctx);
    EXPECT_EQ(node->computes, 0);
    fresh->set(2.0);
    const ValuePtr value = node->eval(ctx);
    EXPECT_EQ(get_value<double>(value), 8.0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 1 — eval() accumulates correctly over N ticks
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, AccumulatesCorrectly) {
    auto inp  = Input<double>::make("inp", 0.0);
    auto node = SumNode::make("sum", inp);

    EXPECT_DOUBLE_EQ(evalSum(inp, node, 1.0), 1.0);
    EXPECT_DOUBLE_EQ(evalSum(inp, node, 2.0), 3.0);
    EXPECT_DOUBLE_EQ(evalSum(inp, node, 3.0), 6.0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 2 — eval() returns cached value on second call without a new tick
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, DirtyGuardCachesResult) {
    auto inp  = Input<double>::make("inp", 0.0);
    auto node = SumNode::make("sum", inp);

    inp->set(5.0);
    EvalContext ctx;
    double first  = get_value<double>(node->eval(ctx));
    double second = get_value<double>(node->eval(ctx)); // no new set(): the node is clean

    EXPECT_DOUBLE_EQ(first,  5.0);
    EXPECT_DOUBLE_EQ(second, 5.0);

    // Verify state was not recomputed: pushing 0 produces sum = 5
    inp->set(0.0);
    double third = get_value<double>(node->eval(ctx));
    EXPECT_DOUBLE_EQ(third, 5.0); // 5 + 0 = 5
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 3 — saveState / restoreState round-trip preserves state
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, SaveRestoreRoundTrip) {
    auto inp  = Input<double>::make("inp", 0.0);
    auto node = SumNode::make("mysum", inp);

    evalSum(inp, node, 10.0);
    evalSum(inp, node, 20.0); // sum = 30

    InMemoryStateStore store;
    store.save({node});

    // Restore into a fresh node with the same name
    auto inp2  = Input<double>::make("inp2", 0.0);
    auto node2 = SumNode::make("mysum", inp2);
    store.restore({node2});

    inp2->set(5.0);
    EvalContext ctx;
    EXPECT_DOUBLE_EQ(get_value<double>(node2->eval(ctx)), 35.0); // 30 + 5
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 4 — restoreState marks the node dirty (invalidate() is called)
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, RestoreMarksNodeDirty) {
    auto inp  = Input<double>::make("inp", 0.0);
    auto node = SumNode::make("mysum", inp);

    evalSum(inp, node, 1.0); // clears dirty
    EXPECT_FALSE(node->dirty());

    InMemoryStateStore store;
    store.save({node});
    store.restore({node}); // restore into the same node

    EXPECT_TRUE(node->dirty());
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 5 — eval() after restoreState produces the correct next output
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, EvalAfterRestoreIsCorrect) {
    auto inp  = Input<double>::make("inp", 0.0);
    auto node = SumNode::make("mysum", inp);

    evalSum(inp, node, 100.0); // sum = 100

    InMemoryStateStore store;
    store.save({node});

    auto inp2  = Input<double>::make("inp2", 0.0);
    auto node2 = SumNode::make("mysum", inp2);
    store.restore({node2});

    EXPECT_DOUBLE_EQ(evalSum(inp2, node2,  7.0), 107.0);
    EXPECT_DOUBLE_EQ(evalSum(inp2, node2,  3.0), 110.0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 6 — Downstream is NOT notified when output value is unchanged
//
// SumNode uses TypedEqualityPolicy<double>. When the base's eval() produces
// the same output twice, notifyDownstream should NOT invalidate downstream.
//
// forceRecompute re-runs the computation without a dirty cascade, so the
// downstream node starts clean and the suppression is observable.
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, EqualityPolicySuppressesNotification) {
    // SumNode with sum = 0 as upstream (constant zero input)
    auto inp  = Input<double>::make("inp", 0.0);
    auto sum1 = SumNode::make("sum1", inp);
    auto sum2 = SumNode::make("sum2", sum1);

    // The Input already holds 0.0, so this set() is a no-op: sum1 and sum2 are
    // dirty only because every node starts dirty.
    inp->set(0.0);
    EvalContext ctx;
    sum1->eval(ctx);

    // Evaluate sum2 to clear its dirty flag
    sum2->eval(ctx);
    EXPECT_FALSE(sum2->dirty());

    // Force recompute sum1 without changing inp (no new cascade).
    // sum1 re-runs doCompute(0.0) → state.sum stays 0.0 (same as cached).
    // TypedEqualityPolicy<double> sees 0.0 == 0.0 → sum2 NOT invalidated.
    EvalContext forceCtx;
    forceCtx.forceRecompute = true;
    sum1->eval(forceCtx);

    EXPECT_FALSE(sum2->dirty()); // equality policy suppressed the notification
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 7 — An unchanged value keeps the cached pointer
//
// The engine detects change by ValuePtr identity, so a node whose value did not
// change must return the pointer it returned last time.
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, UnchangedValueKeepsTheCachedPointer) {
    // AlwaysChangedPolicy on the input, so that setting an equal value still
    // dirties the node and it really re-evaluates.
    auto inp  = Input<double>::make("inp", 0.0, std::make_shared<AlwaysChangedPolicy>());
    auto node = SumNode::make("sum", inp);

    EvalContext ctx;
    inp->set(0.0);
    const ValuePtr first = node->eval(ctx);   // sum = 0

    for (int i = 0; i < 5; ++i) {
        inp->set(0.0);                         // dirty, but the sum stays 0
        ASSERT_TRUE(node->dirty());
        EXPECT_EQ(node->eval(ctx).get(), first.get())
            << "evaluation " << i << ": an unchanged sum must keep the cached pointer";
    }

    inp->set(1.0);                             // sum = 1: a real change
    const ValuePtr changed = node->eval(ctx);
    EXPECT_NE(changed.get(), first.get());
    EXPECT_DOUBLE_EQ(get_value<double>(changed), 1.0);
}

// ─────────────────────────────────────────────────────────────────────────────
// Test 8 — An equality policy compares against the last PUBLISHED value
//
// Under a tolerance policy that is the difference between tracking a slow drift
// and never seeing it. SumNode under EpsilonPolicy(0.6) is fed +0.25 per step.
// Against the last published value, the sum publishes every third step, once it
// has moved 0.75. Against the previous evaluation every step is only 0.25 apart,
// so nothing after the first evaluation would ever publish.
// ─────────────────────────────────────────────────────────────────────────────
TEST(StatefulNodeBase, EqualityPolicyComparesAgainstTheLastPublishedValue) {
    auto inp  = Input<double>::make("inp", 0.0, std::make_shared<AlwaysChangedPolicy>());
    auto node = SumNode::make("sum", inp, std::make_shared<EpsilonPolicy<double>>(0.6));

    int consumerRuns = 0;
    auto consumer = ComputeNode<double, double>::make(
        "consumer", std::make_tuple(std::static_pointer_cast<INode>(node)),
        [&](const double& v) { ++consumerRuns; return v; },
        InvalidationMode::Lazy);

    EvalContext ctx;
    std::vector<double> seen;   // what the consumer read, each time it recomputed
    for (int step = 1; step <= 12; ++step) {
        inp->set(0.25);                        // sum = 0.25 * step
        const int before = consumerRuns;
        const double v = get_value<double>(consumer->eval(ctx));
        if (consumerRuns != before) seen.push_back(v);
    }

    // The first evaluation publishes 0.25; after that, each 0.75 of drift from
    // the last published value publishes again.
    EXPECT_EQ(seen, (std::vector<double>{0.25, 1.0, 1.75, 2.5}));
    EXPECT_DOUBLE_EQ(get_value<double>(node->eval(ctx)), 2.5)
        << "eval() returns the last published value, not the latest sum (3.0)";
}

TEST(StatefulNodeBase, AClassCanGiveItsRestoredValueWithoutSampling) {
    auto old = Input<double>::make("old", 6.);
    auto saved = SumNode::make("sum", old);
    EvalContext ctx;
    saved->eval(ctx);
    InMemoryStateStore store;
    store.save({saved});
    auto fresh = Input<double>::make("fresh", 2.);
    auto optsIn = TestSum<true>::make("sum", fresh);
    auto ordinary = SumNode::make("sum", fresh);
    ASSERT_TRUE(store.restore({optsIn, ordinary}));
    EXPECT_EQ(get_value<double>(optsIn->eval(ctx)), 6.);
    EXPECT_EQ(get_value<double>(ordinary->eval(ctx)), 8.);
    fresh->set(10.);
    EXPECT_EQ(get_value<double>(optsIn->eval(ctx)), 16.);
}

TEST(StatefulNodeBase, FailedPublicationAndFailedPullBothPreserveAnEarlierWatch) {
    auto old = Input<double>::make("old", 6.);
    auto saved = SumNode::make("sum", old);
    EvalContext ctx;
    saved->eval(ctx);
    InMemoryStateStore store;
    store.save({saved});

    bool rejectPublish = false;
    auto policy = std::make_shared<PredicateEqualityPolicy>(
        [&rejectPublish](const ValuePtr&, const ValuePtr&) {
            if (rejectPublish) throw std::runtime_error("publish");
            return false;
        });
    bool rejectPull = true;
    auto fresh = Input<double>::make("fresh", 2.);
    auto upstream = ComputeNode<double, double>::make("pull", {fresh}, [&rejectPull](double x) {
        if (rejectPull) throw std::runtime_error("pull");
        return x;
    });
    auto restored = TestSum<true>::make("sum", upstream, policy);
    ASSERT_TRUE(store.restore({restored}));

    old->set(1.);
    saved->eval(ctx); // 7 in state, but the rejected publication must leave 6 held
    store.save({saved});
    rejectPublish = true;
    EXPECT_THROW(store.restore({restored}), std::runtime_error);
    EXPECT_EQ(restored->takeRestoreMark(), RestoreMark::Unfinished);
    rejectPublish = false;
    EXPECT_THROW(restored->eval(ctx), std::runtime_error);
    rejectPull = false;
    EXPECT_EQ(get_value<double>(restored->eval(ctx)), 6.);
    fresh->set(10.);
    EXPECT_EQ(get_value<double>(restored->eval(ctx)), 17.);
}

namespace {
class FallibleLeaf final : public NodeBase {
public:
    static std::shared_ptr<FallibleLeaf> make() { return std::shared_ptr<FallibleLeaf>(new FallibleLeaf); }
    ValuePtr heldValue() const override { return value_; }
    bool givenSince(const ValuePtr& held) const override {
        if (reject) throw std::runtime_error("cannot say");
        return value_ != held;
    }
    ValuePtr eval(EvalContext&) override {
        markClean();
        return value_;
    }
    void set(double x) {
        value_ = make_value(x);
        invalidate();
    }
    NodeKind kind() const override { return NodeKind::Input; }
    std::string name() const override { return "leaf"; }
    std::vector<NodePtr> inputs() const override { return {}; }
    bool reject = false;
private:
    FallibleLeaf() = default;
    void propagate(Dirtiness incoming) override {
        if (reject) throw std::runtime_error("consumer refuses invalidation");
        NodeBase::propagate(incoming);
    }
    ValuePtr value_ = make_value(2.);
};
}

TEST(StatefulNodeBase, AFailedSourceQueryKeepsWatchingUntilAnInputIsGiven) {
    auto store = sumSnapshot();
    for (bool give : {true, false}) {
        auto source = FallibleLeaf::make();
        auto sum = RollingSumNode::make("restored", source, 8);
        ASSERT_TRUE(store.restore({sum}));
        EvalContext ctx;
        source->reject = true;
        EXPECT_THROW(sum->eval(ctx), std::runtime_error);
        source->reject = false;
        if (give) source->set(10.);
        EXPECT_EQ(get_value<double>(sum->eval(ctx)), give ? 16. : 6.);
    }
}

TEST(StatefulNodeBase, AConsumerThrowAfterPublicationEndsTheOldWatch) {
    auto old = Input<double>::make("old", 6.);
    auto saved = SumNode::make("sum", old);
    EvalContext ctx;
    saved->eval(ctx);
    InMemoryStateStore store;
    store.save({saved});
    auto source = Input<double>::make("new", 2.);
    auto sum = TestSum<true>::make("sum", source);
    ASSERT_TRUE(store.restore({sum}));
    auto consumer = FallibleLeaf::make();
    sum->addDownstream(consumer);
    old->set(1.);
    saved->eval(ctx);
    store.save({saved});
    consumer->reject = true;
    EXPECT_THROW(store.restore({sum}), std::runtime_error);
    EXPECT_EQ(sum->takeRestoreMark(), RestoreMark::Finished);
    consumer->reject = false;
    source->set(10.);
    EXPECT_EQ(get_value<double>(sum->eval(ctx)), 17.);
}

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
