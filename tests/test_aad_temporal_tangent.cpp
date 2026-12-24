// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#include "flywheel/dag_aad.hpp"
#include "flywheel/dag_timeseries.hpp"

#include <gtest/gtest.h>

#include <optional>
#include <stdexcept>

using namespace dag;

namespace {

double tangent(const aad::TemporalTangentNodePtr& node, EvalContext& ctx) {
    const ValuePtr value = node->eval(ctx);
    return get_value<std::vector<double>>(value).front();
}

} // namespace

TEST(AadTemporalTangent, CarriesStateThroughEWMAAndDifferentiableOperations) {
    auto x = Input<double>::make("x", 2.0);
    auto square = ops::ProductNode<double>::make("square", {x, x});
    auto ewma = ts::EWMANode::make("ewma", square, 0.5);
    auto temporal = aad::TemporalTangentNode::make("temporal", {ewma}, {{x, 1.0}});
    EvalContext ctx;

    EXPECT_DOUBLE_EQ(tangent(temporal, ctx), 4.0);
    x->set(3.0);
    EXPECT_DOUBLE_EQ(tangent(temporal, ctx), 5.0);

    aad::Partials local;
    ASSERT_TRUE(ewma->partials(ctx, local));
    ASSERT_EQ(local.entries().size(), 1u);
    EXPECT_DOUBLE_EQ(local.entries().front().d, 0.5);
}

TEST(AadTemporalTangent, TracksRollingMeanAndWindowedSum) {
    auto x = Input<double>::make("x", 1.0);
    auto mean = ts::RollingStats::make("mean", x, 3);
    auto sum = ts::RollingSumNode::make("sum", x, 2);
    auto temporal = aad::TemporalTangentNode::make("temporal", {mean, sum}, {{x, 1.0}});
    EvalContext ctx;

    auto first = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(first[0], 1.0);
    EXPECT_DOUBLE_EQ(first[1], 1.0);

    x->set(3.0);
    auto second = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(second[0], 1.0);
    EXPECT_DOUBLE_EQ(second[1], 2.0);

    x->set(5.0);
    auto third = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(third[0], 1.0);
    EXPECT_DOUBLE_EQ(third[1], 2.0);
}

// A Samples::Present window takes a std::optional<double> and gives no
// partials. A direction that reaches it stops there; one that does not passes
// it by, and its input is never read as a double.
TEST(AadTemporalTangent, APresentWindowIsABarrierToADirectionThatReachesIt) {
    auto x    = Input<double>::make("x", 1.0);
    auto some = ComputeNode<std::optional<double>, double>::make(
        "some", {x}, [](const double& v) { return std::optional<double>{v}; });
    auto present = ts::RollingStats::make("present", some, 3, nullptr, ts::Samples::Present);
    auto reached = aad::TemporalTangentNode::make("reached", {present}, {{x, 1.0}});
    EvalContext ctx;
    EXPECT_THROW(reached->eval(ctx), std::domain_error);

    auto y       = Input<double>::make("y", 1.0);
    auto apart   = Input<std::optional<double>>::make("apart", std::optional<double>{2.0});
    auto window  = ts::RollingStats::make("window", apart, 3, nullptr, ts::Samples::Present);
    auto ewma    = ts::EWMANode::make("ewma", y, 0.5);
    auto root    = ops::SumNode<>::make("root", {window, ewma});
    auto passing = aad::TemporalTangentNode::make("passing", {root}, {{y, 1.0}});
    EXPECT_DOUBLE_EQ(tangent(passing, ctx), 1.0);
    apart->set(std::nullopt);
    y->set(3.0);
    EXPECT_DOUBLE_EQ(tangent(passing, ctx), 1.0);   // 0.5·1 + 0.5·1: the EWMA's own
    EXPECT_EQ(window->count(), 1u);
}

TEST(AadTemporalTangent, TracksDeltaDelayAndTickRate) {
    auto x = Input<double>::make("x", 1.0);
    auto delta = ts::DeltaNode<double>::make("delta", x);
    auto delay = ts::DelayNode<double>::make("delay", x, 1);
    auto tickRate = ts::EWMATickRateNode::make("tickRate", x, 0.5);
    auto temporal = aad::TemporalTangentNode::make(
        "temporal", {delta, delay, tickRate}, {{x, 1.0}});
    EvalContext ctx;

    auto first = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(first[0], 0.0);
    EXPECT_DOUBLE_EQ(first[1], 0.0);
    EXPECT_DOUBLE_EQ(first[2], 0.0);

    x->set(4.0);
    auto second = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(second[0], 0.0);
    EXPECT_DOUBLE_EQ(second[1], 1.0);
    EXPECT_DOUBLE_EQ(second[2], 0.0);
}

TEST(AadTemporalTangent, TracksZScoreAndOutlierGate) {
    auto x = Input<double>::make("x", 1.0);
    auto zscore = ts::ZScoreNode::make("zscore", x, 4);
    auto gate = ts::OutlierGateNode::make("gate", x, 4, 0.0);
    auto temporal = aad::TemporalTangentNode::make(
        "temporal", {zscore, gate}, {{x, 1.0}});
    EvalContext ctx;

    auto first = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(first[0], 0.0);
    EXPECT_DOUBLE_EQ(first[1], 1.0);

    x->set(3.0);
    auto second = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(second[0], 0.0);
    EXPECT_DOUBLE_EQ(second[1], 1.0);

    x->set(4.0);
    auto third = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_NEAR(third[0], 0.0, 1e-14);
    EXPECT_DOUBLE_EQ(third[1], 1.0);
}

TEST(AadTemporalTangent, TracksRateLimiterAndConditionBranches) {
    auto x = Input<double>::make("x", 1.0);
    auto condition = Input<bool>::make("condition", true);
    auto negated = ops::NegateNode<double>::make("negated", x);
    auto selected = ConditionNode::make("selected", condition, negated, x);
    auto limiter = ts::RateLimiterNode<double>::make("limiter", x, 2.0);
    auto temporal = aad::TemporalTangentNode::make(
        "temporal", {selected, limiter}, {{x, 1.0}});
    EvalContext ctx;

    auto first = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(first[0], -1.0);
    EXPECT_DOUBLE_EQ(first[1], 1.0);

    x->set(1.5);
    auto second = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(second[0], -1.0);
    EXPECT_DOUBLE_EQ(second[1], 1.0);

    condition->set(false);
    x->set(4.0);
    auto third = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(third[0], 1.0);
    EXPECT_DOUBLE_EQ(third[1], 1.0);
}

TEST(AadTemporalTangent, OpaqueComputeNodeIsABarrier) {
    auto x = Input<double>::make("x", 2.0);
    using Compute = ComputeNode<double, double>;
    auto opaque = Compute::make(
        "opaque", std::make_tuple(NodePtr{x}),
        [](const double& value) { return 2.0 * value; });
    auto temporal = aad::TemporalTangentNode::make("temporal", {opaque}, {{x, 1.0}});
    EvalContext ctx;

    EXPECT_THROW(temporal->eval(ctx), std::domain_error);
}

TEST(AadTemporalTangent, EWMAKeepsAnOpaqueContributionAfterSwitchingBranches) {
    auto x = Input<double>::make("x", 2.0);
    auto opaque = ComputeNode<double, double>::make(
        "opaque", std::make_tuple(NodePtr{x}), [](double v) { return 2.0 * v; });
    auto active = Input<bool>::make("active", true);
    auto selected = ConditionNode::make("selected", active, opaque, x);
    auto ewma = ts::EWMANode::make("ewma", selected, 0.5);
    auto temporal = aad::TemporalTangentNode::make("temporal", {ewma}, {{x, 1.0}});
    EvalContext ctx;

    EXPECT_THROW(temporal->eval(ctx), std::domain_error);
    active->set(false);
    x->set(3.0);
    EXPECT_THROW(temporal->eval(ctx), std::domain_error);
}

TEST(AadTemporalTangent, DelayReportsBarrierOnlyWhenOpaqueSampleEmerges) {
    auto x = Input<double>::make("x", 2.0);
    auto opaque = ComputeNode<double, double>::make(
        "opaque", std::make_tuple(NodePtr{x}), [](double v) { return 2.0 * v; });
    auto active = Input<bool>::make("active", true);
    auto selected = ConditionNode::make("selected", active, opaque, x);
    auto delay = ts::DelayNode<double>::make("delay", selected, 1);
    auto temporal = aad::TemporalTangentNode::make("temporal", {delay}, {{x, 1.0}});
    EvalContext ctx;

    EXPECT_DOUBLE_EQ(tangent(temporal, ctx), 0.0);
    active->set(false);
    x->set(3.0);
    EXPECT_THROW(temporal->eval(ctx), std::domain_error);
    x->set(4.0);
    EXPECT_DOUBLE_EQ(tangent(temporal, ctx), 1.0);
}

TEST(AadTemporalTangent, RestorePreservesCurrentSampleInEitherRootOrder) {
    for (bool squareFirst : {true, false}) {
        auto x = Input<double>::make("x", 2.0);
        auto square = ops::ProductNode<double>::make("square", {x, x});
        auto ewma = ts::EWMANode::make("ewma", square, 0.5);
        std::vector<NodePtr> roots{square, ewma};
        if (!squareFirst) std::swap(roots[0], roots[1]);
        auto temporal = aad::TemporalTangentNode::make("temporal", roots, {{x, 1.0}});
        EvalContext ctx;
        temporal->eval(ctx);
        InMemoryStateStore store;
        store.save({ewma});
        ASSERT_TRUE(store.restore({ewma}));
        x->set(3.0);
        const ValuePtr result = temporal->eval(ctx);
        const auto& values = get_value<std::vector<double>>(result);
        EXPECT_DOUBLE_EQ(values[squareFirst ? 0 : 1], 6.0);
        EXPECT_DOUBLE_EQ(values[squareFirst ? 1 : 0], 3.0);
    }
}

TEST(AadTemporalTangent, RepeatedRootPullsDoNotAdvanceAStatefulNodeTwice) {
    auto x = Input<double>::make("x", 1.0);
    auto ewma = ts::EWMANode::make("ewma", x, 0.5);
    auto temporal = aad::TemporalTangentNode::make(
        "temporal", {ewma, ewma}, {{x, 1.0}});
    EvalContext ctx;

    auto first = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(first[0], 1.0);
    EXPECT_DOUBLE_EQ(first[1], 1.0);
    x->set(3.0);
    auto second = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(second[0], 1.0);
    EXPECT_DOUBLE_EQ(second[1], 1.0);
}

TEST(AadTemporalTangent, RejectsForceRecompute) {
    auto x = Input<double>::make("x", 1.0);
    auto ewma = ts::EWMANode::make("ewma", x, 0.5);
    auto temporal = aad::TemporalTangentNode::make("temporal", {ewma}, {{x, 1.0}});
    EvalContext ctx;
    ctx.forceRecompute = true;

    EXPECT_THROW(temporal->eval(ctx), std::invalid_argument);
}

TEST(AadTemporalTangent, RestoreClearsAccumulatedSensitivity) {
    auto x = Input<double>::make("x", 1.0);
    auto ewma = ts::EWMANode::make("ewma", x, 0.5);
    auto delta = ts::DeltaNode<double>::make("delta", x);
    auto temporal = aad::TemporalTangentNode::make("temporal", {ewma, delta}, {{x, 1.0}});
    EvalContext ctx;

    auto first = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(first[0], 1.0);
    EXPECT_DOUBLE_EQ(first[1], 0.0);
    x->set(3.0);
    auto second = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(second[0], 1.0);
    EXPECT_DOUBLE_EQ(second[1], 0.0);

    InMemoryStateStore store;
    store.save({ewma, delta});
    ASSERT_TRUE(store.restore({ewma, delta}));
    x->set(5.0);
    auto restored = get_value<std::vector<double>>(temporal->eval(ctx));
    EXPECT_DOUBLE_EQ(restored[0], 0.5);
    EXPECT_DOUBLE_EQ(restored[1], 1.0);
}

int main(int argc, char** argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
