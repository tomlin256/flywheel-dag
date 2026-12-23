// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// aad::TangentNode: a node whose value is a forward sweep's tangents, so an
// engine delivers several roots' derivatives in one direction through
// addOutput.

#include <gtest/gtest.h>
#include "aad_test_graphs.hpp"
#include "allocation_counter.hpp"
#include "test_nodes.hpp"
#include "flywheel/dag.hpp"
#include "flywheel/dag_aad_tape.hpp"
#include "flywheel/dag_async.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_ops.hpp"
#include "flywheel/dag_timeseries.hpp"
#include <cmath>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

using namespace dag;
using aad_test::expectClose;
using Tangents = std::vector<double>;

namespace {

// Checks the node's value on one graph, seeded on two inputs at a time,
// against a pass and the analytic directional derivative.
template<typename Graph>
void expectTheTapesTangents(const Graph& g) {
    const std::vector<InputPtr<double>> ins = g.inputs();
    const std::vector<double> gradient = g.gradient();
    for (std::size_t i = 0; i < ins.size(); ++i) {
        const std::size_t j = (i + 1) % ins.size();
        const std::vector<aad::Seed> seeds = {{ins[i], 1.0}, {ins[j], 0.5}};
        auto node = aad::TangentNode::make("tangents", {g.root}, seeds);
        EvalContext ctx;
        const ValuePtr v = node->eval(ctx);
        const Tangents& value = get_value<Tangents>(v);
        EXPECT_EQ(value, aad::tangents({g.root}, seeds));
        ASSERT_EQ(value.size(), 1u);
        expectClose(value[0], gradient[i] + 0.5 * gradient[j]);
    }
}

// True when a generic functor is running on duals, which it does once each
// time a tape records its node.
template<typename T>
constexpr bool isDual() { return !std::is_same_v<std::decay_t<T>, double>; }

// sel takes e^x, so b, on the branch it did not take, is pulled only by root2.
// When b moves, root2's pull evaluates it. sel does not hear it, because it did
// not take b, so root1 stays clean.
struct StaleBranch {
    InputPtr<bool>   cond  = Input<bool>::make("cond", true);
    InputPtr<double> x     = Input<double>::make("x", 1.0);
    InputPtr<double> y     = Input<double>::make("y", 4.0);
    NodePtr          b     = ops::SqrtNode<>::make("b", y);
    NodePtr          sel   = ConditionNode::make("sel", cond, ops::ExpNode<>::make("a", x), b);
    NodePtr          root1 = ops::ProductNode<>::make("root1", {sel, Input<double>::make("two", 2.0)});
    NodePtr          root2 = ops::SumNode<>::make("root2", {b, Input<double>::make("one", 1.0)});
};

} // namespace

// ─────────────────────────────────────────────────────────────────────────────
// Its value
// ─────────────────────────────────────────────────────────────────────────────

TEST(AadTangentNode, MatchesTheTape) {
    expectTheTapesTangents(aad_test::SumOfTerms{});
    expectTheTapesTangents(aad_test::LogTimesRoot{});
    expectTheTapesTangents(aad_test::PowerOfDifference{});
    expectTheTapesTangents(aad_test::TrigOfRatio{});
    expectTheTapesTangents(aad_test::InverseTrig{});
    expectTheTapesTangents(aad_test::PolarRoundTrip{});
}

// x·y and x + y are 6 and 5 at (2, 3) and at (3, 2), so x·y's own callback
// fires once. Their derivatives along x move from (3, 1) to (2, 1), and the
// node delivers both.
TEST(AadTangentNode, DeliversTangentsThatMoveWhileTheValuesStandStill) {
    async::Engine engine;
    auto x = async::AsyncInput<double>::make("x", 2.0);
    auto y = async::AsyncInput<double>::make("y", 3.0);
    engine.addSource(x);
    engine.addSource(y);
    auto xy       = ops::ProductNode<>::make("xy", {x, y});
    auto sum      = ops::SumNode<>::make("x+y", {x, y});
    auto tangents = aad::TangentNode::make("d/dx", {xy, sum}, {{x, 1.0}});
    std::vector<double> values;
    std::vector<Tangents> delivered;
    engine.addOutput<double>(xy, [&](const double& v) { values.push_back(v); });
    engine.addOutput<Tangents>(tangents, [&](const Tangents& t) { delivered.push_back(t); });

    engine.step();
    x->post(3.0);
    y->post(2.0);
    engine.step();

    EXPECT_EQ(values, (std::vector<double>{6.0}));
    ASSERT_EQ(delivered.size(), 2u);
    EXPECT_EQ(delivered[0], (Tangents{3.0, 1.0}));
    EXPECT_EQ(delivered[1], (Tangents{2.0, 1.0}));
}

// Both roots read e^x through one DifferentiableNode. One tape records it
// once, so its functor runs on duals once.
TEST(AadTangentNode, OneTapeServesEveryRoot) {
    auto x = Input<double>::make("x", 1.5);
    int duals = 0;
    auto ex = aad::DifferentiableNode<1>::make("exp", {x},
        [&duals](const auto& v) {
            using std::exp;
            if constexpr (isDual<decltype(v)>()) ++duals;
            return exp(v);
        });
    auto product  = ops::ProductNode<>::make("e^x.x", {ex, x});
    auto sum      = ops::SumNode<>::make("e^x+x", {ex, x});
    auto tangents = aad::TangentNode::make("d/dx", {product, sum}, {{x, 1.0}});
    EvalContext ctx;
    const ValuePtr v = tangents->eval(ctx);
    EXPECT_EQ(duals, 1);
    const Tangents& t = get_value<Tangents>(v);
    ASSERT_EQ(t.size(), 2u);
    expectClose(t[0], std::exp(1.5) * 2.5);
    expectClose(t[1], std::exp(1.5) + 1.0);
}

TEST(AadTangentNode, RecordsOnlyWhenSomethingUpstreamFired) {
    auto x = Input<double>::make("x", 1.5);
    auto y = Input<double>::make("y", 0.4);
    int duals = 0;
    auto f = aad::DifferentiableNode<2>::make("f", {x, y},
        [&duals](const auto& a, const auto& b) {
            using std::exp;
            if constexpr (isDual<decltype(a)>()) ++duals;
            return a * exp(b);
        });
    auto tangents = aad::TangentNode::make("d/dx", {f}, {{x, 1.0}});
    EvalContext ctx;
    const ValuePtr first = tangents->eval(ctx);
    EXPECT_EQ(duals, 1);

    EXPECT_FALSE(tangents->dirty());
    EXPECT_EQ(tangents->eval(ctx).get(), first.get());
    EXPECT_EQ(duals, 1);

    y->set(0.9);
    EXPECT_TRUE(tangents->dirty());
    const ValuePtr second = tangents->eval(ctx);
    EXPECT_EQ(duals, 2);
    EXPECT_NE(second.get(), first.get());
    EXPECT_EQ(get_value<Tangents>(second), aad::tangents({f}, {{x, 1.0}}));
}

// ─────────────────────────────────────────────────────────────────────────────
// What it publishes
// ─────────────────────────────────────────────────────────────────────────────

// x + k and x − k both move one for one with x. Each cycle that moves x
// records a tape, which the dual calls count, and the tangents are delivered
// once.
TEST(AadTangentNode, AnUnchangedTangentIsNotDelivered) {
    async::Engine engine;
    auto x = async::AsyncInput<double>::make("x", 2.0);
    engine.addSource(x);
    auto k = Input<double>::make("k", 3.0);
    int duals = 0;
    auto sum = aad::DifferentiableNode<2>::make("x+k", {x, k},
        [&duals](const auto& a, const auto& b) {
            if constexpr (isDual<decltype(a)>()) ++duals;
            return a + b;
        });
    auto diff     = ops::DiffNode<>::make("x-k", x, k);
    auto tangents = aad::TangentNode::make("d/dx", {sum, diff}, {{x, 1.0}});
    std::vector<Tangents> delivered;
    engine.addOutput<Tangents>(tangents, [&](const Tangents& t) { delivered.push_back(t); });

    engine.step();
    for (const double v : {5.0, 7.0, 11.0}) {
        x->post(v);
        engine.step();
    }

    EXPECT_EQ(duals, 4);
    ASSERT_EQ(delivered.size(), 1u);
    EXPECT_EQ(delivered[0], (Tangents{1.0, 1.0}));
}

// ─────────────────────────────────────────────────────────────────────────────
// Roots that leave each other dirty
// ─────────────────────────────────────────────────────────────────────────────

// After y moves, the pull of root2 evaluates b, and sel does not hear it, so
// root1 stays clean and the node ends clean. x's move then reaches the node,
// and a tape recorded after both pulls holds both roots.
TEST(AadTangentNode, ABranchNotTakenLeavesNoRootDirty) {
    StaleBranch g;
    auto tangents = aad::TangentNode::make("tangents", {g.root1, g.root2}, {{g.x, 1.0}, {g.y, 1.0}});
    EvalContext ctx;
    tangents->eval(ctx);
    EXPECT_FALSE(tangents->dirty());   // b is new, and its first pull did not reach sel

    g.y->set(9.0);
    const ValuePtr afterY = tangents->eval(ctx);
    EXPECT_FALSE(g.root1->dirty());
    EXPECT_FALSE(tangents->dirty());
    const Tangents& t = get_value<Tangents>(afterY);
    ASSERT_EQ(t.size(), 2u);
    expectClose(t[0], 2.0 * std::exp(1.0));   // root1 = 2·e^x
    expectClose(t[1], 1.0 / 6.0);             // root2 = √y + 1, at y = 9

    g.x->set(2.0);
    const ValuePtr afterX = tangents->eval(ctx);
    expectClose(get_value<Tangents>(afterX)[0], 2.0 * std::exp(2.0));
    EXPECT_FALSE(tangents->dirty());

    StaleBranch h;
    h.root1->eval(ctx);
    h.root2->eval(ctx);
    h.y->set(9.0);
    h.root1->eval(ctx);
    h.root2->eval(ctx);
    EXPECT_FALSE(h.root1->dirty());
    EXPECT_NO_THROW(aad::Tape({h.root1, h.root2}));
}

// k is always dirty, and the tape's pulls evaluate it again, so the roots end
// every evaluation dirty, and the node with them. It neither hangs nor throws,
// and the move of x still reaches it.
TEST(AadTangentNode, AnAlwaysDirtyNodeKeepsItDirty) {
    auto k        = test_nodes::AlwaysFiring::make(2.0);
    auto x        = Input<double>::make("x", 3.0);
    auto kx       = ops::ProductNode<>::make("k.x", {k, x});
    auto kxx      = ops::ProductNode<>::make("k.x.x", {k, x, x});
    auto tangents = aad::TangentNode::make("d/dx", {kx, kxx}, {{x, 1.0}});
    EvalContext ctx;
    const ValuePtr before = tangents->eval(ctx);
    EXPECT_EQ(get_value<Tangents>(before), (Tangents{2.0, 12.0}));
    EXPECT_TRUE(tangents->dirty());

    x->set(5.0);
    EXPECT_TRUE(tangents->dirty());
    const ValuePtr after = tangents->eval(ctx);
    EXPECT_EQ(get_value<Tangents>(after), (Tangents{2.0, 20.0}));
    EXPECT_TRUE(tangents->dirty());
}

// k·x·x − (k + 1), where k is always dirty and reaches the root by two paths,
// so the root stays dirty after its own pull. The node records it anyway, as
// AadGradientNode.RecordsARootThatStaysDirty does.
TEST(AadTangentNode, RecordsARootThatStaysDirty) {
    auto k        = test_nodes::AlwaysFiring::make(2.0);
    auto x        = Input<double>::make("x", 3.0);
    auto root     = ops::DiffNode<>::make("root", ops::ProductNode<>::make("k.x.x", {k, x, x}),
                                          ops::SumNode<>::make("k+1", {k, Input<double>::make("one", 1.0)}));
    auto tangents = aad::TangentNode::make("d/dx", {root}, {{x, 1.0}});
    EvalContext ctx;
    EXPECT_EQ(get_value<Tangents>(tangents->eval(ctx)), (Tangents{12.0}));
    EXPECT_TRUE(root->dirty());
    EXPECT_TRUE(tangents->dirty());

    x->set(5.0);
    EXPECT_EQ(get_value<Tangents>(tangents->eval(ctx)), (Tangents{20.0}));
}

// ─────────────────────────────────────────────────────────────────────────────
// It leaves the graph as its roots' eval() leaves it
// ─────────────────────────────────────────────────────────────────────────────

// The first root is sel·x, where sel picks e^x or a counted functor of y. With
// the exponential taken, sel does not hear a move of y, so the node stays clean.
// When x moves and moves back, the node records a tape, as the dual calls show,
// without reading the branch not taken, although a seed sits on that branch's
// node.
TEST(AadTangentNode, EvaluatesOnlyWhatItsRootsDo) {
    auto x    = Input<double>::make("x", 2.0);
    auto y    = Input<double>::make("y", 3.0);
    auto cond = Input<bool>::make("cond", false);
    int evals = 0, duals = 0;
    auto counted = ComputeNode<double, double>::make("counted", {y},
        [&evals](const double& v) { ++evals; return v + 1.0; });
    auto ex = aad::DifferentiableNode<1>::make("exp", {x},
        [&duals](const auto& v) {
            using std::exp;
            if constexpr (isDual<decltype(v)>()) ++duals;
            return exp(v);
        });
    auto sel      = ConditionNode::make("sel", cond, ex, counted);
    auto root     = ops::ProductNode<>::make("root", {sel, x});
    auto square   = ops::ProductNode<>::make("x.x", {x, x});
    auto tangents = aad::TangentNode::make("tangents", {root, square},
                                           {{x, 1.0}, {counted, 1.0}});
    EvalContext ctx;

    // counted is taken: along x, root moves by counted's value and square by
    // 2x. Along counted, root moves by x.
    EXPECT_EQ(get_value<Tangents>(tangents->eval(ctx)), (Tangents{4.0 + 2.0, 4.0}));
    EXPECT_EQ(evals, 1);

    // e^x is taken: root moves by (1 + x)·e^x, and counted is off the tape.
    cond->set(true);
    const ValuePtr before = tangents->eval(ctx);
    const Tangents& t = get_value<Tangents>(before);
    expectClose(t[0], 3.0 * std::exp(2.0));
    EXPECT_EQ(t[1], 4.0);
    EXPECT_FALSE(counted->dirty());
    const int dualsBefore = duals;

    y->set(4.0);
    EXPECT_TRUE(counted->dirty());
    EXPECT_FALSE(tangents->dirty());

    x->set(3.0);
    x->set(2.0);
    EXPECT_TRUE(tangents->dirty());
    const ValuePtr after = tangents->eval(ctx);
    EXPECT_EQ(duals, dualsBefore + 1);
    EXPECT_EQ(evals, 1);
    EXPECT_TRUE(counted->dirty());
    EXPECT_EQ(after.get(), before.get());   // the same tangents, so still published
}

// ─────────────────────────────────────────────────────────────────────────────
// Rejections
// ─────────────────────────────────────────────────────────────────────────────

// With the opaque branch taken, the seed on x sits above a barrier. Once the
// condition switches, the node, still dirty, gives e^x.
TEST(AadTangentNode, ThrowsWhatItsTapeThrows) {
    auto x        = Input<double>::make("x", 2.0);
    auto cond     = Input<bool>::make("cond", true);
    auto opaque   = ComputeNode<double, double>::make("opaque", {x},
        [](const double& v) { return v * v; });
    auto ex       = ops::ExpNode<>::make("exp", x);
    auto sel      = ConditionNode::make("sel", cond, opaque, ex);
    auto tangents = aad::TangentNode::make("tangents", {sel}, {{x, 1.0}});
    EvalContext ctx;
    EXPECT_THROW(tangents->eval(ctx), std::domain_error);
    EXPECT_TRUE(tangents->dirty());

    cond->set(false);
    const ValuePtr v = tangents->eval(ctx);
    ASSERT_EQ(get_value<Tangents>(v).size(), 1u);
    expectClose(get_value<Tangents>(v)[0], std::exp(2.0));
    EXPECT_FALSE(tangents->dirty());

    auto i       = Input<int>::make("i", 2);
    auto ofAnInt = aad::TangentNode::make("ofAnInt", {i}, {{i, 1.0}});
    EXPECT_THROW(ofAnInt->eval(ctx), std::invalid_argument);
    EXPECT_TRUE(ofAnInt->dirty());
}

TEST(AadTangentNode, RejectsEmptyOrNullRootsOrSeeds) {
    auto x = Input<double>::make("x", 2.0);
    EXPECT_THROW(aad::TangentNode::make("t", {}, {{x, 1.0}}), std::invalid_argument);
    EXPECT_THROW(aad::TangentNode::make("t", {x, nullptr}, {{x, 1.0}}), std::invalid_argument);
    EXPECT_THROW(aad::TangentNode::make("t", {x}, {}), std::invalid_argument);
    EXPECT_THROW(aad::TangentNode::make("t", {x}, {{x, 1.0}, {nullptr, 1.0}}),
                 std::invalid_argument);
}

// ─────────────────────────────────────────────────────────────────────────────
// In a graph and an engine
// ─────────────────────────────────────────────────────────────────────────────

TEST(AadTangentNode, ItsInputsAreItsRoots) {
    auto x        = Input<double>::make("x", 1.0);
    auto k        = Input<double>::make("k", 2.0);
    auto ewma     = ts::EWMANode::make("ewma", x, 0.5);
    auto product  = ops::ProductNode<>::make("ewma.k", {ewma, k});
    auto sum      = ops::SumNode<>::make("x+k", {x, k});
    auto tangents = aad::TangentNode::make("tangents", {product, sum}, {{k, 1.0}});
    EXPECT_EQ(tangents->inputs(), (std::vector<NodePtr>{product, sum}));
    EXPECT_EQ(tangents->name(), "tangents");
    EXPECT_EQ(tangents->kind(), NodeKind::Compute);
    EXPECT_EQ(dynamic_cast<aad::IDifferentiable*>(tangents.get()), nullptr);

    async::Engine engine;
    engine.addOutput<Tangents>(tangents, [](const Tangents&) {});
    const std::vector<StatefulNodePtr> found = engine.discoverStatefulNodes();
    ASSERT_EQ(found.size(), 1u);
    EXPECT_EQ(std::dynamic_pointer_cast<ts::EWMANode>(found[0]), ewma);
}

// ─────────────────────────────────────────────────────────────────────────────
// The tape it keeps
// ─────────────────────────────────────────────────────────────────────────────

namespace {

/// Two sources, and a graph over them with a stateful node, a differentiable
/// node, an n-ary product and two ops:
///   level = EWMA(a),  blend = level·b + √level/b,  root = blend·level·b − √blend
struct Sourced {
    std::shared_ptr<async::AsyncInput<double>> a = async::AsyncInput<double>::make("a", 1.0);
    std::shared_ptr<async::AsyncInput<double>> b = async::AsyncInput<double>::make("b", 2.0);
    NodePtr level = ts::EWMANode::make("level", a, 0.25);
    NodePtr blend = aad::DifferentiableNode<2>::make("blend", {level, b},
        [](const auto& x, const auto& y) {
            using std::sqrt;
            return x * y + sqrt(x) / y;
        });
    NodePtr root = ops::DiffNode<>::make("root",
        ops::ProductNode<>::make("area", {blend, level, b}),
        ops::SqrtNode<>::make("sqrt(blend)", blend));

    void post(int i) const {
        a->post(1.0 + 0.01 * (i % 37));
        b->post(2.0 + 0.02 * (i % 41));
    }
};

} // namespace

// The tangents move on every cycle, so every cycle records the node's tape
// again, sweeps it and delivers, and once warm none of it allocates.
TEST(AadTangentNode, AllocatesNothingOnceWarm) {
    async::Engine engine;
    const Sourced g;
    engine.addSource(g.a);
    engine.addSource(g.b);
    const std::vector<NodePtr> roots = {g.root, g.blend};
    const std::vector<aad::Seed> seeds = {{g.a, 1.0}, {g.b, 0.5}};
    auto along = aad::TangentNode::make("along", roots, seeds);
    long delivered = 0;
    double sum = 0.0;
    bool compare = true;
    engine.addOutput<Tangents>(along, [&](const Tangents& value) {
        ++delivered;
        sum += value[0] + value[1];
        if (compare) { EXPECT_EQ(value, aad::tangents(roots, seeds)); }
    });

    for (int i = 0; i < 50; ++i) {
        g.post(i);
        engine.step();
    }
    EXPECT_EQ(delivered, 50);

    compare = false;
    delivered = 0;
    const long allocations = allocation_counter::allocations_during([&] {
        for (int i = 50; i < 250; ++i) {
            g.post(i);
            engine.step();
        }
    });
    EXPECT_EQ(allocations, 0);
    EXPECT_EQ(delivered, 200);
    EXPECT_NE(sum, 0.0);
}

// Two roots over one always-dirty node. The second root's pull evaluates that
// node again, which leaves the first root dirty. Recorded right after its own
// pull, the first root is read clean, and the functor under it has run once.
// Recorded after both pulls, it would be evaluated again by the record.
TEST(AadTangentNode, RecordsEachRootRightAfterItsPull) {
    auto clock = test_nodes::AlwaysFiring::make(2.0);
    int runs = 0;
    auto first = aad::DifferentiableNode<1>::make("first", {clock},
        [&runs](const auto& c) {
            if (!isDual<decltype(c)>()) ++runs;
            return 3.0 * c;
        });
    auto k      = Input<double>::make("k", 5.0);
    auto second = ops::ProductNode<>::make("second", {clock, k});
    auto along  = aad::TangentNode::make("along the clock", {first, second}, {{clock, 1.0}});

    EvalContext ctx;
    const ValuePtr held = along->eval(ctx);
    EXPECT_EQ(get_value<Tangents>(held), (Tangents{3.0, 5.0}));
    EXPECT_EQ(runs, 1);

    const ValuePtr again = along->eval(ctx);   // still dirty: the clock is
    EXPECT_EQ(get_value<Tangents>(again), (Tangents{3.0, 5.0}));
    EXPECT_EQ(runs, 2);
}

// k·x·x − (k + 1) twice over, where k is always dirty and reaches the root by
// two paths. The node records both roots on the tape it keeps, at each
// evaluation.
TEST(AadTangentNode, KeepsItsTapeOverARootThatStaysDirty) {
    auto k     = test_nodes::AlwaysFiring::make(2.0);
    auto x     = Input<double>::make("x", 3.0);
    auto root  = ops::DiffNode<>::make("root", ops::ProductNode<>::make("k.x.x", {k, x, x}),
        ops::SumNode<>::make("k+1", {k, Input<double>::make("one", 1.0)}));
    auto along = aad::TangentNode::make("along", {root, root}, {{x, 1.0}});
    EvalContext ctx;
    for (const double v : {3.0, 5.0, 7.0, 11.0}) {
        x->set(v);
        const ValuePtr t = along->eval(ctx);
        EXPECT_EQ(get_value<Tangents>(t), (Tangents{4.0 * v, 4.0 * v}));
        EXPECT_TRUE(along->dirty());
    }
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
