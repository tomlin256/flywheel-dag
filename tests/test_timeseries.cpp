// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#include <gtest/gtest.h>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include "flywheel/dag.hpp"
#include "flywheel/dag_engine.hpp"
#include "flywheel/dag_state_store.hpp"
#include "flywheel/dag_timeseries.hpp"
#include "stateful_node_rows.hpp"

using namespace dag;
using namespace dag::ts;

// ── Helper function ──────────────────────────────────────────────────────────
template<typename Node>
double get_value(const std::shared_ptr<Node>& n) {
    EvalContext ctx;
    return get_value<double>(n->eval(ctx));
}

// ─────────────────────────────────────────────────────────────────────────────
// TimeSeries Tests
// ─────────────────────────────────────────────────────────────────────────────

namespace {
using Snapshot = nlohmann::json;

Snapshot snapshotOf(const StatefulNodePtr& node) {
    Snapshot json = Snapshot::object();
    dag::detail::JsonNodeState state(json, "node 'n'");
    node->saveState(state);
    return json;
}

void readSnapshot(const StatefulNodePtr& node, Snapshot json, bool complete) {
    dag::detail::JsonNodeState state(json, "node 'n'", complete);
    node->restoreState(state);
}
}

TEST(TimeSeriesTests, AStandInIsNotSavedAsAValueBeforeTheNextSample) {
    for (const auto& row : stateful_node_rows::everyStatefulNode()) {
        const char* key = nullptr;
        if (row.name == "DeltaNode<double>") key = "delta";
        else if (row.name == "DelayNode<double>") key = "delayed";
        else if (row.name == "LatchedDebounceNode") key = "edge";
        else continue;
        SCOPED_TRACE(row.name);
        auto source = row.make("n", 1);
        for (int k = 1; k <= 3; ++k) source.push(k);
        auto legacy = snapshotOf(source.node);
        ASSERT_EQ(legacy.erase(key), 1u);
        auto standIn = legacy;
        standIn["standIn"] = true;

        for (bool fresh : {false, true}) {
            auto node = row.make("n", 1);
            ValuePtr before;
            if (!fresh) {
                for (int k = 1; k <= 5; ++k) before = node.push(k);
            }
            for (bool complete : {false, true}) {
                readSnapshot(node.node, complete ? standIn : legacy, complete);
                EXPECT_EQ(snapshotOf(node.node), standIn);
                finishRestore({node.node});
                EvalContext ctx;
                const ValuePtr held = std::dynamic_pointer_cast<INode>(node.node)->eval(ctx);
                if (before) {
                    EXPECT_EQ(held, before);
                } else if (row.name == "LatchedDebounceNode") {
                    EXPECT_FALSE(get_value<std::optional<bool>>(held).has_value());
                } else {
                    EXPECT_EQ(get_value<double>(held), 0.0);
                }
                EXPECT_EQ(snapshotOf(node.node), standIn);
            }
            node.push(4);
            const auto next = snapshotOf(node.node);
            EXPECT_TRUE(next.contains(key));
            EXPECT_FALSE(next.contains("standIn"));

            for (bool complete : {false, true}) {
                auto both = standIn;
                both[key] = row.name == "LatchedDebounceNode" ? Snapshot(false) : Snapshot(99.0);
                try {
                    readSnapshot(node.node, both, complete);
                    FAIL() << "accepted standIn beside " << key;
                } catch (const std::runtime_error& e) {
                    EXPECT_TRUE(std::string_view(e.what()).contains("both 'standIn' and '" + std::string(key) + "'"));
                }
                EXPECT_EQ(snapshotOf(node.node), next);
                auto bad = standIn;
                bad["standIn"] = 1;
                EXPECT_THROW(readSnapshot(node.node, bad, complete), std::runtime_error);
                EXPECT_EQ(snapshotOf(node.node), next);
            }
        }
    }
}

TEST(TimeSeriesTests, NonfiniteDeltaAndDelayedValuesAreSaved) {
    EvalContext ctx;
    for (const double sign : {-1.0, 1.0}) {
        const double max = std::numeric_limits<double>::max() * sign;
        auto input = Input<double>::make("x", -max);
        auto delta = DeltaNode<double>::make("n", input);
        delta->eval(ctx);
        input->set(max);
        ASSERT_TRUE(std::isinf(get_value<double>(delta->eval(ctx))));
        const auto bag = snapshotOf(delta);
        EXPECT_EQ(bag.at("delta"), sign < 0 ? "-Infinity" : "Infinity");
        EXPECT_FALSE(bag.contains("standIn"));
    }
    for (const double x : {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        auto input = Input<double>::make("x", x);
        auto delay = DelayNode<double>::make("n", input, 1);
        delay->eval(ctx);
        input->set(2.0);
        ASSERT_FALSE(std::isfinite(get_value<double>(delay->eval(ctx))));
        const auto bag = snapshotOf(delay);
        EXPECT_EQ(bag.at("delayed"), std::isnan(x) ? "NaN" : "Infinity");
        EXPECT_FALSE(bag.contains("standIn"));
    }
}

TEST(TimeSeriesTests, OnlyASnapshotWithoutASampledKeyDefaultsToSampled) {
    EvalContext ctx;
    for (const auto& row : stateful_node_rows::everyStatefulNode()) {
        if (row.name != "ThresholdNode" && row.name != "DebounceCountNode" && row.name != "LatchedDebounceNode")
            continue;
        SCOPED_TRACE(row.name);
        auto original = row.make("n", 1);
        auto unsampled = snapshotOf(original.node);
        ASSERT_EQ(unsampled.at("sampled"), false);
        auto legacy = unsampled;
        legacy.erase("sampled");
        auto node = row.make("n", 1);
        node.push(10);
        readSnapshot(node.node, unsampled, true);
        EXPECT_EQ(snapshotOf(node.node), unsampled);
        finishRestore({node.node});
        EXPECT_EQ(snapshotOf(node.node), unsampled);
        EXPECT_TRUE(node.same(node.push(11), original.push(11)));

        readSnapshot(node.node, legacy, false);
        finishRestore({node.node});
        const auto held = std::dynamic_pointer_cast<INode>(node.node)->eval(ctx);
        if (row.name != "LatchedDebounceNode") {
            EXPECT_FALSE(get_value<bool>(held));
        }
        EXPECT_EQ(snapshotOf(node.node).at("sampled"), true);
    }
}

TEST(TimeSeriesTests, AZScoreNodeGivesTheStatsItSharesTheirRestoredValue) {
    auto x = Input<double>::make("x", 1.0);
    auto original = ZScoreNode::make("z", x, 4);
    EvalContext ctx;
    for (const double sample : {1.0, 2.0, 9.0}) {
        x->set(sample);
        original->eval(ctx);
    }
    InMemoryStateStore store;
    store.save({original});
    auto y = Input<double>::make("y", 0.0);
    auto stats = RollingStats::make("shared", y, 4);
    auto restored = ZScoreNode::make("z", y, stats);
    ASSERT_TRUE(store.restore({restored}));
    EXPECT_EQ(get_value<double>(stats->eval(ctx)), 4.0);
    EXPECT_EQ(stats->count(), 3u);
}

// RollingStats + ZScore — detect anomalies in ramp + spike
// ─────────────────────────────────────────────────────────────────────────────
TEST(TimeSeriesTests, RollingStatsAndZScore) {
    auto raw   = Input<double>::make("raw", 0.0);
    auto stats = RollingStats::make("stats", raw, 5);
    auto z     = ZScoreNode::make("z", raw, stats);

    std::vector<double> series = { 1, 2, 3, 4, 5, 6, 7, 100, 8, 9 };

    EvalContext ctx;
    int t = 0;
    for (double v : series) {
        raw->set(v);
        stats->eval(ctx);
        double zv = get_value<double>(z->eval(ctx));

        if (t == 7) {
            // At the spike (100) the previous window is 3..7: mean 5, stddev ≈ 1.58,
            // so z ≈ (100-5)/1.58 ≈ 60.
            EXPECT_GT(std::abs(zv), 50.0); // Spike is clearly anomalous
        } else {
            // Normal values should have z-score closer to 0
            EXPECT_LT(std::abs(zv), 5.0);
        }
        ++t;
    }
}

// OutlierGateNode — imputes spike with rolling mean
// ─────────────────────────────────────────────────────────────────────────────
TEST(TimeSeriesTests, OutlierGateNode) {
    auto raw  = Input<double>::make("raw", 0.0);
    auto gate = OutlierGateNode::make("gate", raw, 5, 2.5);

    std::vector<double> series = { 10, 11, 10.5, 9.8, 10.2, 9.9, 150.0, 10.1, 10.3 };

    EvalContext ctx;
    int t = 0;
    for (double v : series) {
        raw->set(v);
        double cleaned = get_value<double>(gate->eval(ctx));

        if (t == 6) {
            // Spike at 150 should be flagged as outlier
            EXPECT_TRUE(gate->lastWasOutlier());
            // And replaced with rolling mean (≈10)
            EXPECT_LT(cleaned, 100.0); // Much less than 150
        } else {
            // Normal values pass through roughly unchanged
            EXPECT_LT(std::abs(cleaned - v), 1.0);
        }
        ++t;
    }
}

// EWMANode — a set() to the value the Input holds leaves it clean
// ─────────────────────────────────────────────────────────────────────────────
TEST(TimeSeriesTests, EWMANodeAndLaziness) {
    auto raw  = Input<double>::make("raw", 0.0);
    auto ewma = EWMANode::make("ewma", raw, 0.3);

    std::vector<double> series = { 0, 10, 10, 10, 0, 0, 5, 5 };

    EvalContext ctx;
    for (double v : series) {
        raw->set(v);
        double e = get_value<double>(ewma->eval(ctx));
        (void)e; // suppress unused warning
    }

    // The series ended on 5, and an Input ignores a set() to the value it holds.
    raw->set(5.0);
    EXPECT_FALSE(ewma->dirty());
}

// ThresholdNode + DebounceCountNode — alarm after N consecutive ticks
// ─────────────────────────────────────────────────────────────────────────────
TEST(TimeSeriesTests, ThresholdAndDebounce) {
    auto raw   = Input<double>::make("raw", 0.0);
    auto above = ThresholdNode<double>::make("above50", raw, 50.0,
                     ThresholdNode<double>::Direction::Above, 2.0);
    auto alarm = DebounceCountNode::make("alarm", above, 3);

    // Series with: spike to 80 at t=2, then sustained rise at t=5-7
    std::vector<double> series = { 10, 20, 80, 20, 30, 55, 60, 65, 40, 55, 60, 65, 70 };

    EvalContext ctx;
    int t = 0;
    bool alarmFiredAt7 = false, alarmFiredAt11 = false;
    for (double v : series) {
        raw->set(v);
        get_value<bool>(above->eval(ctx));
        bool al = get_value<bool>(alarm->eval(ctx));

        if (t == 7 && al) alarmFiredAt7 = true;  // Alarm fires after 3 sustained ticks
        if (t == 11 && al) alarmFiredAt11 = true; // Fires again after the dip at t=8
        ++t;
    }

    EXPECT_TRUE(alarmFiredAt7);
    EXPECT_TRUE(alarmFiredAt11);
}

// RollingMinMaxNode + DeltaNode — range and rate of change
// ─────────────────────────────────────────────────────────────────────────────
TEST(TimeSeriesTests, MinMaxAndDelta) {
    auto raw    = Input<double>::make("raw", 0.0);
    auto minmax = RollingMinMaxNode::make("minmax", raw, 4);
    auto delta  = DeltaNode<double>::make("delta", raw);

    std::vector<double> series = { 5, 3, 8, 1, 7, 4, 9, 2 };

    EvalContext ctx;
    int t = 0;
    for (double v : series) {
        raw->set(v);
        auto [mn, mx] = get_value<std::pair<double,double>>(minmax->eval(ctx));
        double d = get_value<double>(delta->eval(ctx));

        // Min should always be <= max
        EXPECT_LE(mn, mx);

        // Delta should match difference from previous (or 0 on first tick)
        if (t > 0) {
            EXPECT_DOUBLE_EQ(d, v - series[t-1]);
        } else {
            EXPECT_DOUBLE_EQ(d, 0.0);
        }
        ++t;
    }
}

TEST(TimeSeriesTests, IntegralDeltaBoundaries) {
    using T = std::int64_t;
    constexpr T lo = std::numeric_limits<T>::lowest();
    constexpr T hi = std::numeric_limits<T>::max();
    auto raw = Input<T>::make("raw", lo);
    auto delta = DeltaNode<T>::make("delta", raw);
    EvalContext ctx;

    EXPECT_EQ(get_value<T>(delta->eval(ctx)), 0);
    raw->set(hi);
    EXPECT_THROW(delta->eval(ctx), std::overflow_error);
    raw->set(lo + 1);
    EXPECT_EQ(get_value<T>(delta->eval(ctx)), 1);
    raw->set(hi);
    EXPECT_THROW(delta->eval(ctx), std::overflow_error);

    auto reverseRaw = Input<T>::make("reverseRaw", hi);
    auto reverse = DeltaNode<T>::make("reverse", reverseRaw);
    EXPECT_EQ(get_value<T>(reverse->eval(ctx)), 0);
    reverseRaw->set(lo);
    EXPECT_THROW(reverse->eval(ctx), std::overflow_error);
    reverseRaw->set(-1);
    EXPECT_EQ(get_value<T>(reverse->eval(ctx)), lo);
    reverseRaw->set(hi - 1);
    EXPECT_EQ(get_value<T>(reverse->eval(ctx)), hi);
}

TEST(TimeSeriesTests, UnsignedDeltaWraps) {
    auto raw = Input<unsigned>::make("raw", 5u);
    auto delta = DeltaNode<unsigned>::make("delta", raw);
    EvalContext ctx;
    EXPECT_EQ(get_value<unsigned>(delta->eval(ctx)), 0u);
    raw->set(3u);
    EXPECT_EQ(get_value<unsigned>(delta->eval(ctx)), std::numeric_limits<unsigned>::max() - 1u);
}

TEST(TimeSeriesTests, IntegralRateLimiterDistances) {
    using T = std::int64_t;
    constexpr T lo = std::numeric_limits<T>::lowest();
    constexpr T hi = std::numeric_limits<T>::max();
    auto raw = Input<T>::make("raw", lo);
    auto limited = RateLimiterNode<T>::make("limited", raw, hi);
    EvalContext ctx;
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), lo);
    raw->set(-2);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), lo);
    raw->set(-1);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), -1);
    raw->set(hi);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), hi);
    raw->set(lo);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), lo);
    raw->set(0);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), 0);
    raw->set(lo);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), lo);
}

TEST(TimeSeriesTests, UnsignedRateLimiterDistances) {
    using T = std::uint64_t;
    constexpr T hi = std::numeric_limits<T>::max();
    auto raw = Input<T>::make("raw", hi);
    auto limited = RateLimiterNode<T>::make("limited", raw, hi);
    EvalContext ctx;
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), hi);
    raw->set(1);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), hi);
    raw->set(0);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), 0);
    raw->set(hi - 1);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), 0);
    raw->set(hi);
    EXPECT_EQ(get_value<T>(limited->eval(ctx)), hi);
}

TEST(TimeSeriesTests, SmallIntegralRateLimiterDistances) {
    EvalContext ctx;
    auto signedRaw = Input<std::int8_t>::make("signedRaw", -128);
    auto signedLimited = RateLimiterNode<std::int8_t>::make("signedLimited", signedRaw, 127);
    EXPECT_EQ(get_value<std::int8_t>(signedLimited->eval(ctx)), -128);
    signedRaw->set(126);
    EXPECT_EQ(get_value<std::int8_t>(signedLimited->eval(ctx)), 126);

    auto unsignedRaw = Input<std::uint8_t>::make("unsignedRaw", 255);
    auto unsignedLimited = RateLimiterNode<std::uint8_t>::make("unsignedLimited", unsignedRaw, 255);
    EXPECT_EQ(get_value<std::uint8_t>(unsignedLimited->eval(ctx)), 255);
    unsignedRaw->set(0);
    EXPECT_EQ(get_value<std::uint8_t>(unsignedLimited->eval(ctx)), 0);

    auto boolRaw = Input<bool>::make("boolRaw", false);
    auto boolLimited = RateLimiterNode<bool>::make("boolLimited", boolRaw, true);
    EXPECT_FALSE(get_value<bool>(boolLimited->eval(ctx)));
    boolRaw->set(true);
    EXPECT_TRUE(get_value<bool>(boolLimited->eval(ctx)));

    auto negativeRaw = Input<int>::make("negativeRaw", 0);
    auto negativeLimited = RateLimiterNode<int>::make("negativeLimited", negativeRaw, -1);
    EXPECT_EQ(get_value<int>(negativeLimited->eval(ctx)), 0);
    negativeRaw->set(1);
    EXPECT_EQ(get_value<int>(negativeLimited->eval(ctx)), 1);
}

// RateLimiterNode — a Lazy consumer skips while the limiter holds
//
// The sink is declared Lazy, which is how a consumer asks for suppression: an
// EAGER sink recomputes on every upstream change, so it could not show it.
// ValueSlot.RateLimiterReleaseReachesAnEagerConsumerToo covers the Eager case.
// ─────────────────────────────────────────────────────────────────────────────
TEST(TimeSeriesTests, RateLimiterNode) {
    auto raw     = Input<double>::make("raw", 0.0);
    auto limited = RateLimiterNode<double>::make("limited", raw, 2.0);

    int recomputes = 0;
    auto sink = ComputeNode<double, double>::make(
        "sink",
        std::make_tuple(std::static_pointer_cast<INode>(limited)),
        [&](const double& v) { ++recomputes; return v; },
        InvalidationMode::Lazy
    );

    std::vector<double> vals = { 0, 0.5, 1.0, 1.5, 2.0, 2.3, 2.5, 4.0, 4.1 };

    EvalContext ctx;
    for (double v : vals) {
        raw->set(v);
        get_value<double>(limited->eval(ctx));
        get_value<double>(sink->eval(ctx));
    }

    // A value less than 2.0 from the last emitted one is held, so the sink
    // recomputes fewer times than the input is set.
    EXPECT_LT(recomputes, static_cast<int>(vals.size()));
}

// ─────────────────────────────────────────────────────────────────────────────
// EWMATickRateNode tests
// ─────────────────────────────────────────────────────────────────────────────

// The first eval applies one tick to the initial rate of 0.0: the result is alpha.
TEST(TimeSeriesTests, EWMATickRateFirstEvalReturnsAlpha) {
    auto trigger = Input<double>::make("t", 0.0);
    auto rate    = EWMATickRateNode::make("rate", trigger, 0.5);
    EvalContext ctx;
    double v = get_value<double>(rate->eval(ctx));
    EXPECT_DOUBLE_EQ(v, 0.5);
}

// Each trigger folds in one tick: rate = alpha + (1 − alpha)·rate.
TEST(TimeSeriesTests, EWMATickRateMatchesManualEWMA) {
    const double alpha = 0.5;
    auto trigger = Input<double>::make("t", 0.0);
    auto rate    = EWMATickRateNode::make("rate", trigger, alpha);

    EvalContext ctx;
    double expected = 0.0;
    for (int i = 0; i < 10; ++i) {
        trigger->set(static_cast<double>(i + 1));  // new value each tick
        expected = alpha + (1.0 - alpha) * expected;
        double v = get_value<double>(rate->eval(ctx));
        EXPECT_DOUBLE_EQ(v, expected);
    }
}

// Evaluating the node after the trigger fires leaves it clean.
TEST(TimeSeriesTests, EWMATickRateNotDirtyWhenTriggerClean) {
    auto trigger = Input<double>::make("t", 0.0);
    auto rate    = EWMATickRateNode::make("rate", trigger, 0.5);

    EvalContext ctx;
    trigger->set(1.0);
    rate->eval(ctx);
    EXPECT_FALSE(rate->dirty());
}

// Alpha controls convergence rate: higher alpha converges faster.
TEST(TimeSeriesTests, EWMATickRateAlphaControlsConvergence) {
    auto t1   = Input<double>::make("t1", 0.0);
    auto t2   = Input<double>::make("t2", 0.0);
    auto fast = EWMATickRateNode::make("fast", t1, 0.8);
    auto slow = EWMATickRateNode::make("slow", t2, 0.1);

    EvalContext ctx;
    for (int i = 0; i < 5; ++i) {
        t1->set(static_cast<double>(i + 1));
        t2->set(static_cast<double>(i + 1));
        fast->eval(ctx);
        slow->eval(ctx);
    }
    EXPECT_GT(get_value<double>(fast->eval(ctx)), get_value<double>(slow->eval(ctx)));
}

// After a restore, the next tick continues from the saved rate.
TEST(TimeSeriesTests, EWMATickRateStateRoundTrip) {
    const double alpha = 0.5;
    auto trigger = Input<double>::make("rate.trigger", 0.0);
    auto rate    = EWMATickRateNode::make("rate", trigger, alpha);

    EvalContext ctx;
    double savedRate = 0.0;
    for (int i = 0; i < 5; ++i) {
        trigger->set(static_cast<double>(i + 1));
        savedRate = alpha + (1.0 - alpha) * savedRate;
        rate->eval(ctx);
    }
    EXPECT_DOUBLE_EQ(get_value<double>(rate->eval(ctx)), savedRate);

    InMemoryStateStore store;
    store.save({rate});

    // A fresh node under the same name: state is keyed by node name.
    auto trigger2 = Input<double>::make("rate.trigger", 0.0);
    auto rate2    = EWMATickRateNode::make("rate", trigger2, alpha);
    store.restore({rate2});

    // The next tick on rate2 continues from the saved rate.
    trigger2->set(1.0);
    double v2       = get_value<double>(rate2->eval(ctx));
    double expected = alpha + (1.0 - alpha) * savedRate;
    EXPECT_DOUBLE_EQ(v2, expected);
}

// ─────────────────────────────────────────────────────────────────────────────
// LatchedDebounceNode tests
//
// Wired through ThresholdNode<double> so each tick sets a distinct raw value: an
// Input drops a repeated one, and the latch must see every tick while the
// boolean stays true, as it does when a real input changes every tick under a
// persisting condition.
// ─────────────────────────────────────────────────────────────────────────────

// raw → ThresholdNode (above `level`) → LatchedDebounceNode(required). A true
// tick sets a fresh value above the level, a false tick a fresh one below it.
struct LatchFixture {
    std::shared_ptr<Input<double>>       raw;
    std::shared_ptr<LatchedDebounceNode> node;
    int tick = 0;

    explicit LatchFixture(std::size_t required, double level = 50.0) {
        raw  = Input<double>::make("raw", 0.0);
        auto thresh = ThresholdNode<double>::make(
            "thresh", raw, level, ThresholdNode<double>::Direction::Above);
        node = LatchedDebounceNode::make("latch", thresh, required);
    }

    std::optional<bool> push_true() {
        raw->set(51.0 + static_cast<double>(++tick));  // distinct value each call
        EvalContext ctx;
        return get_value<std::optional<bool>>(node->eval(ctx));
    }

    std::optional<bool> push_false() {
        raw->set(0.0 - static_cast<double>(++tick));  // distinct value below threshold
        EvalContext ctx;
        return get_value<std::optional<bool>>(node->eval(ctx));
    }
};

// Onset fires exactly once after N consecutive true ticks.
TEST(LatchedDebounceNodeTests, OnsetAfterNTicks) {
    LatchFixture f(3);
    EXPECT_EQ(f.push_true(), std::nullopt);             // count=1
    EXPECT_EQ(f.push_true(), std::nullopt);             // count=2
    EXPECT_EQ(f.push_true(), std::make_optional(true)); // onset
}

// nullopt on every tick while latched — no repeated onset.
TEST(LatchedDebounceNodeTests, NulloptWhileLatched) {
    LatchFixture f(2);
    f.push_true();
    EXPECT_EQ(f.push_true(), std::make_optional(true)); // onset

    EXPECT_EQ(f.push_true(), std::nullopt);
    EXPECT_EQ(f.push_true(), std::nullopt);
}

// Resolved fires exactly once on first false after onset; nullopt on further false ticks.
TEST(LatchedDebounceNodeTests, ResolvedOnFirstFalseAfterOnset) {
    LatchFixture f(2);
    f.push_true();
    f.push_true();  // onset

    EXPECT_EQ(f.push_false(), std::make_optional(false)); // resolved
    EXPECT_EQ(f.push_false(), std::nullopt);               // already unlatched
}

// nullopt while unlatched and input stays false — no resolved without prior onset.
TEST(LatchedDebounceNodeTests, NulloptWhenUnlatchedAndFalse) {
    LatchFixture f(3);
    EXPECT_EQ(f.push_false(), std::nullopt);
    EXPECT_EQ(f.push_false(), std::nullopt);
    EXPECT_EQ(f.push_false(), std::nullopt);
}

// Count resets on premature false — onset requires N fresh consecutive trues.
TEST(LatchedDebounceNodeTests, CountResetsOnPrematureFalse) {
    LatchFixture f(3);
    f.push_true();                                       // count=1
    f.push_true();                                       // count=2
    EXPECT_EQ(f.push_false(), std::nullopt);             // reset — not latched

    EXPECT_EQ(f.push_true(), std::nullopt);              // count=1
    EXPECT_EQ(f.push_true(), std::nullopt);              // count=2
    EXPECT_EQ(f.push_true(), std::make_optional(true));  // onset
}

// State save/restore mid-active: no spurious onset on next true tick after restore.
TEST(LatchedDebounceNodeTests, StateSaveRestoreNoSpuriousOnset) {
    LatchFixture f(3);
    f.push_true();
    f.push_true();
    EXPECT_EQ(f.push_true(), std::make_optional(true));  // latched=true

    InMemoryStateStore store;
    store.save({f.node});

    // Fresh chain with same node name — restore latched=true into it.
    LatchFixture f2(3);
    store.restore({f2.node});

    // Next true tick on restored node: already latched, must not fire onset again.
    EXPECT_EQ(f2.push_true(), std::nullopt);

    // First false tick: resolved, because latched=true was restored.
    EXPECT_EQ(f2.push_false(), std::make_optional(false));
}

// What an engine output callback receives. A transition fires, and so does the
// return to nullopt on the next cycle, because that is a change of value too.
// Nothing fires between them. So a callback must still ignore nullopt, and it
// runs once per transition rather than once per cycle.
TEST(LatchedDebounceNodeTests, EngineCallbacksFireOnTransitionsAndOnTheReturnToNullopt) {
    auto in    = Input<bool>::make("in", false, std::make_shared<AlwaysChangedPolicy>());
    auto latch = LatchedDebounceNode::make("latch", in, 2);

    async::Engine engine;
    std::string seen;
    engine.addOutput<std::optional<bool>>(latch, [&](const std::optional<bool>& t) {
        seen += !t ? 'n' : (*t ? 'T' : 'F');
    });

    for (const bool x : {false, true, true, true, true, false, false, false}) {
        in->set(x);
        engine.step();
    }

    // input:     F  T  T  T  T  F  F  F
    // output:    n  n  T  n  n  F  n  n
    // delivered: n     T  n     F  n
    EXPECT_EQ(seen, "nTnFn");
}

// ─────────────────────────────────────────────────────────────────────────────
// makeTimeDelayNode<T> — the value as of now − horizonUs
// ─────────────────────────────────────────────────────────────────────────────

namespace {
// Drive both inputs and read the optional output for one cycle.
std::optional<double> evalDelay(
    const std::shared_ptr<Input<double>>& value,
    const std::shared_ptr<Input<std::int64_t>>& timeUs,
    const ComputeNodePtr<std::optional<double>, double, std::int64_t>& node,
    double v, std::int64_t t) {
    value->set(v);
    timeUs->set(t);
    EvalContext ctx;
    return get_value<std::optional<double>>(node->eval(ctx));
}

// The value, or a failure and NaN when there is none. clang-tidy's bugprone-unchecked-optional-access cannot see a
// check in ASSERT_TRUE(opt.has_value()), because gtest hides the condition, so a bare *opt or opt.value() after it is
// reported. A check in a function that returns is one it can see.
double valueOrFail(const std::optional<double>& v) {
    if (!v.has_value()) {
        ADD_FAILURE() << "the delayed value is absent";
        return std::numeric_limits<double>::quiet_NaN();
    }
    return *v;
}
} // namespace

TEST(TimeDelayNode, WarmupYieldsNulloptUntilHorizonElapses) {
    auto value = Input<double>::make("mid", 0.0);
    auto timeUs = Input<std::int64_t>::make("t", 0);
    auto delay = makeTimeDelayNode<double>("mid.delay1s", value, timeUs, 1'000'000);

    // First sample at t=0: no history a full second ago → nullopt.
    EXPECT_FALSE(evalDelay(value, timeUs, delay, 100.0, 0).has_value());
    // 0.4s and 0.9s later: still inside the 1s horizon → nullopt.
    EXPECT_FALSE(evalDelay(value, timeUs, delay, 101.0, 400'000).has_value());
    EXPECT_FALSE(evalDelay(value, timeUs, delay, 102.0, 900'000).has_value());
    // 1.2s: the as-of instant (0.2s) now has the t=0 sample (100) at or before it.
    EXPECT_DOUBLE_EQ(valueOrFail(evalDelay(value, timeUs, delay, 103.0, 1'200'000)), 100.0);
}

TEST(TimeDelayNode, TracksValueAsOfHorizonAgo) {
    auto value = Input<double>::make("mid", 0.0);
    auto timeUs = Input<std::int64_t>::make("t", 0);
    auto delay = makeTimeDelayNode<double>("mid.delay5s", value, timeUs, 5'000'000);

    // (t seconds, mid): the mid in effect changes at 0s,2s,6s,8s,12s.
    EXPECT_FALSE(evalDelay(value, timeUs, delay, 100.0,  0).has_value());        // asOf −5s
    EXPECT_FALSE(evalDelay(value, timeUs, delay, 110.0,  2'000'000).has_value()); // asOf −3s
    // t=6s → asOf 1s → mid at 1s was still 100 (changed to 110 only at 2s).
    EXPECT_DOUBLE_EQ(valueOrFail(evalDelay(value, timeUs, delay, 120.0, 6'000'000)), 100.0);
    // t=8s → asOf 3s → mid at 3s was 110 (changed at 2s).
    EXPECT_DOUBLE_EQ(valueOrFail(evalDelay(value, timeUs, delay, 130.0, 8'000'000)), 110.0);
    // t=12s → asOf 7s → mid at 7s was 120 (changed at 6s).
    EXPECT_DOUBLE_EQ(valueOrFail(evalDelay(value, timeUs, delay, 140.0, 12'000'000)), 120.0);
}

TEST(TimeDelayNode, RobustToLongUpdateGap) {
    // A quiet stream: one update, then a 40s gap. A tick-count DelayNode
    // could never resolve; the time delay resolves against the last known value.
    auto value = Input<double>::make("mid", 0.0);
    auto timeUs = Input<std::int64_t>::make("t", 0);
    auto delay = makeTimeDelayNode<double>("mid.delay1s", value, timeUs, 1'000'000);

    EXPECT_FALSE(evalDelay(value, timeUs, delay, 100.0, 0).has_value());
    // 40s later, mid moves to 105. As of 39s the mid was still 100 (last known).
    EXPECT_DOUBLE_EQ(valueOrFail(evalDelay(value, timeUs, delay, 105.0, 40'000'000)), 100.0);
    // 41s: as of 40s the mid was 105 (the update landed at 40s). No dup sample was
    // stored for the unchanged 105, but the query still resolves correctly.
    EXPECT_DOUBLE_EQ(valueOrFail(evalDelay(value, timeUs, delay, 105.0, 41'000'000)), 105.0);
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingSumNode
//
// The thing worth testing hardest is that "incremental" never means "drifting":
// the node never subtracts a sample that leaves, so its sum holds nothing that
// sample left. RollingSumWindow, below, holds that at the edges.
// ─────────────────────────────────────────────────────────────────────────────

namespace {

/// The naive definition this node has to match: sum of the last `window`
/// values, computed from scratch.
double naiveTrailingSum(const std::vector<double>& xs, std::size_t upTo,
                        std::size_t window) {
    const std::size_t first = (upTo + 1 > window) ? (upTo + 1 - window) : 0;
    double total = 0.0;
    for (std::size_t i = first; i <= upTo; ++i) total += xs[i];
    return total;
}

}  // namespace

TEST(RollingSumNodeTests, MatchesNaiveSumBeforeTheWindowFills) {
    auto in  = Input<double>::make("in", 0.0);
    auto sum = RollingSumNode::make("sum", in, 5);

    EvalContext ctx;
    const std::vector<double> xs{1.0, 2.0, 3.0};
    for (std::size_t i = 0; i < xs.size(); ++i) {
        in->set(xs[i]);
        const double got = get_value<double>(sum->eval(ctx));
        EXPECT_DOUBLE_EQ(got, naiveTrailingSum(xs, i, 5)) << "at tick " << i;
        EXPECT_EQ(sum->filled(), i + 1);
    }
    EXPECT_EQ(sum->capacity(), 5u);
}

TEST(RollingSumNodeTests, EvictsTheOldestOnceFull) {
    auto in  = Input<double>::make("in", 0.0);
    auto sum = RollingSumNode::make("sum", in, 3);

    EvalContext ctx;
    const std::vector<double> xs{1.0, 2.0, 3.0, 4.0, 5.0};
    for (std::size_t i = 0; i < xs.size(); ++i) {
        in->set(xs[i]);
        EXPECT_DOUBLE_EQ(get_value<double>(sum->eval(ctx)),
                         naiveTrailingSum(xs, i, 3)) << "at tick " << i;
    }
    // Last three are 3+4+5 = 12.
    EXPECT_DOUBLE_EQ(get_value<double>(sum->eval(ctx)), 12.0);
    EXPECT_EQ(sum->filled(), 3u);
}

// The headline check: 10k pseudo-random ticks, incremental vs naive.
TEST(RollingSumNodeTests, IncrementalMatchesNaiveOverALongRandomSequence) {
    constexpr std::size_t kWindow = 50;
    auto in  = Input<double>::make("in", 0.0);
    auto sum = RollingSumNode::make("sum", in, kWindow);

    // Deterministic pseudo-random values spanning several orders of magnitude,
    // which is where an incremental total drifts fastest.
    std::vector<double> xs;
    xs.reserve(10000);
    std::uint64_t state = 88172645463325252ull;
    for (int i = 0; i < 10000; ++i) {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        const double mantissa = static_cast<double>(state % 1000000) / 1000.0;
        const double scale    = (i % 100 == 0) ? 1e6 : 1.0;   // occasional big print
        xs.push_back(mantissa * scale);
    }

    EvalContext ctx;
    double worst = 0.0;
    for (std::size_t i = 0; i < xs.size(); ++i) {
        in->set(xs[i]);
        const double got      = get_value<double>(sum->eval(ctx));
        const double expected = naiveTrailingSum(xs, i, kWindow);
        const double scale    = std::max(1.0, std::abs(expected));
        worst = std::max(worst, std::abs(got - expected) / scale);
    }
    EXPECT_LT(worst, 1e-9) << "worst relative deviation from the naive sum was " << worst;
}

// Catastrophic cancellation. 1e16 + 1.0 == 1e16 in IEEE double (the gap at that
// magnitude is 2), so a total that holds 1e16 absorbs the small values added to
// it: the information is lost, not merely rounded. A total that took 1e16 back
// out by subtraction when it left would stay short by what was absorbed. The node
// never subtracts: once 1e16 has left, its sum comes from the samples in the
// window alone.
TEST(RollingSumNodeTests, RecoversFromCatastrophicCancellation) {
    constexpr std::size_t kWindow = 4;
    auto in  = Input<double>::make("in", 0.0);
    auto sum = RollingSumNode::make("sum", in, kWindow);

    EvalContext ctx;
    in->set(1e16);
    sum->eval(ctx);

    // Flush the huge value out with ordinary ones. They must be DISTINCT:
    // Input<double>'s equality policy suppresses a repeated value, so setting
    // 1.0 twenty times would advance the window exactly once.
    for (int i = 1; i <= 20; ++i) {
        in->set(static_cast<double>(i));
        sum->eval(ctx);
    }

    // The window now holds the last four values, 17..20.
    EXPECT_DOUBLE_EQ(get_value<double>(sum->eval(ctx)), 17.0 + 18.0 + 19.0 + 20.0)
        << "the sum still holds what absorbing 1e16 lost, after 1e16 has left "
           "the window";
}

TEST(RollingSumNodeTests, SaveRestoreRoundTrip) {
    auto in  = Input<double>::make("in", 0.0);
    auto sum = RollingSumNode::make("sum", in, 4);

    EvalContext ctx;
    const std::vector<double> xs{1.5, 2.5, 3.5, 4.5, 5.5};
    for (double x : xs) { in->set(x); sum->eval(ctx); }
    const double before = get_value<double>(sum->eval(ctx));

    InMemoryStateStore store;
    store.save({ sum });

    // A fresh node restored from the snapshot must continue the same series.
    auto in2  = Input<double>::make("in", 0.0);
    auto sum2 = RollingSumNode::make("sum", in2, 4);
    ASSERT_TRUE(store.restore({ sum2 }));

    EvalContext ctx2;
    EXPECT_DOUBLE_EQ(sum2->sum(), before);
    EXPECT_EQ(sum2->filled(), sum->filled());

    // And both advance identically from here.
    in->set(9.0);  const double next1 = get_value<double>(sum->eval(ctx));
    in2->set(9.0); const double next2 = get_value<double>(sum2->eval(ctx2));
    EXPECT_DOUBLE_EQ(next1, next2);
}

TEST(RollingSumNodeTests, WindowStatusReportsCapacityAndFilled) {
    auto in     = Input<double>::make("in", 0.0);
    auto sum    = RollingSumNode::make("sum", in, 3);
    auto status = sum->windowStatusNode();

    EvalContext ctx;
    in->set(1.0); sum->eval(ctx);
    auto st = get_value<WindowStatus>(status->eval(ctx));
    EXPECT_EQ(st.capacity, 3u);
    EXPECT_EQ(st.filled,   1u);
    EXPECT_FALSE(st.full());

    in->set(2.0); sum->eval(ctx);
    in->set(3.0); sum->eval(ctx);
    st = get_value<WindowStatus>(status->eval(ctx));
    EXPECT_EQ(st.filled, 3u);
    EXPECT_TRUE(st.full());
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingStats — the stats of the window's samples alone
//
// Every value RollingStats publishes is computed from the samples in its window
// and from nothing else, so the rounding a sample's arithmetic left goes when
// the sample does. The input takes AlwaysChangedPolicy, so a repeated sample
// still advances the window.
// ─────────────────────────────────────────────────────────────────────────────

namespace {

InputPtr<double> alwaysFiringInput() {
    return Input<double>::make("in", 0.0, std::make_shared<AlwaysChangedPolicy>());
}

void pushSample(const InputPtr<double>& in, const RollingStatsPtr& stats, double x,
                EvalContext& ctx) {
    in->set(x);
    stats->eval(ctx);
}

/// splitmix64, a fully specified generator: every platform draws the same samples.
std::uint64_t splitmix64(std::uint64_t& state) {
    std::uint64_t x = (state += 0x9e3779b97f4a7c15ULL);
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/// A sample drawn uniformly from [0, 1).
double uniform01(std::uint64_t& state) {
    return static_cast<double>(splitmix64(state) >> 11) * 0x1.0p-53;
}

/// The mean and the sample standard deviation of xs, computed directly.
struct DirectStats {
    double mean;
    double stddev;
};

DirectStats directStats(const std::deque<double>& xs) {
    double sum = 0.0;
    for (const double x : xs) sum += x;
    const double mean = sum / static_cast<double>(xs.size());
    double squares = 0.0;
    for (const double x : xs) squares += (x - mean) * (x - mean);
    const double stddev = xs.size() < 2
        ? 0.0 : std::sqrt(squares / static_cast<double>(xs.size() - 1));
    return {mean, stddev};
}

/// A RollingStats beside the window it should hold, kept by the test.
struct Tracked {
    explicit Tracked(std::size_t window)
        : in(alwaysFiringInput()), stats(RollingStats::make("stats", in, window)),
          size(window) {}

    void take(double x) {
        pushSample(in, stats, x, ctx);
        samples.push_back(x);
        if (samples.size() > size) samples.pop_front();
    }

    InputPtr<double>   in;
    RollingStatsPtr    stats;
    std::size_t        size;
    std::deque<double> samples;
    EvalContext        ctx;
};

/// A RollingSumNode beside the window it should hold, kept by the test.
struct TrackedSum {
    explicit TrackedSum(std::size_t window)
        : in(alwaysFiringInput()), sum(RollingSumNode::make("sum", in, window)),
          size(window) {}

    void take(double x) {
        in->set(x);
        sum->eval(ctx);
        samples.push_back(x);
        if (samples.size() > size) samples.pop_front();
    }

    /// The sum of the samples in the window, oldest first.
    double windowSum() const {
        double total = 0.0;
        for (const double x : samples) total += x;
        return total;
    }

    InputPtr<double>   in;
    RollingSumNodePtr  sum;
    std::size_t        size;
    std::deque<double> samples;
    EvalContext        ctx;
};

}  // namespace

// Once the window holds only zeros, the mean and the variance are exactly 0, at
// every push, however far the window has turned over.
TEST(RollingStatsWindow, AWindowOfZerosReadsZero) {
    constexpr int kWindow = 100;
    auto in    = alwaysFiringInput();
    auto stats = RollingStats::make("stats", in, kWindow);

    EvalContext ctx;
    int wrong = 0;
    int firstWrong = 0;
    double meanThere = 0.0;
    for (int push = 1; push <= 4 + 300; ++push) {
        pushSample(in, stats, push <= 4 ? 7e-3 : 0.0, ctx);
        if (push < 4 + kWindow) continue;   // a sample of 7e-3 is still in the window
        if (stats->mean() != 0.0 || stats->variance() != 0.0) {
            if (wrong++ == 0) { firstWrong = push; meanThere = stats->mean(); }
        }
    }
    EXPECT_EQ(wrong, 0) << "first at push " << firstWrong << ", where the mean was " << meanThere;
}

// Samples that are all at least 0 never give a negative mean, and the window of
// zeros that ends each run reads exactly 0.
TEST(RollingStatsWindow, NonNegativeSamplesNeverGiveANegativeMean) {
    constexpr std::size_t kWindow = 100;
    std::uint64_t rng = 12345;
    int negative = 0;
    int nonZeroAtEnd = 0;
    for (int run = 0; run < 200; ++run) {
        auto in    = alwaysFiringInput();
        auto stats = RollingStats::make("stats", in, kWindow);
        EvalContext ctx;
        const std::uint64_t samples = 1 + splitmix64(rng) % 500;
        for (std::uint64_t i = 0; i < samples + kWindow; ++i) {
            pushSample(in, stats, i < samples ? uniform01(rng) * 0.02 : 0.0, ctx);
            if (stats->mean() < 0.0) ++negative;
        }
        if (stats->mean() != 0.0) ++nonZeroAtEnd;
    }
    EXPECT_EQ(negative, 0) << "pushes that read a negative mean";
    EXPECT_EQ(nonZeroAtEnd, 0) << "runs whose window of zeros did not read 0";
}

// A series that moves and then holds still: once the window holds one value, the
// mean is that value and the variance 0, exactly, so a ZScoreNode over the same
// stats scores the next sample of it 0. The movement lasts from 500 to 563
// samples, so the series holds still at every point of the window's turnover.
TEST(RollingStatsWindow, AFlatWindowAfterMovementHasNoSpread) {
    constexpr std::size_t kWindow = 64;
    constexpr double kFlat = 1e4;
    for (std::size_t moving = 500; moving < 500 + kWindow; ++moving) {
        auto in    = alwaysFiringInput();
        auto stats = RollingStats::make("stats", in, kWindow);
        auto z     = ZScoreNode::make("z", in, stats);

        EvalContext ctx;
        std::uint64_t rng = 5;
        for (std::size_t i = 0; i < moving; ++i) {
            in->set(kFlat + (uniform01(rng) - 0.5) * 100.0);
            z->eval(ctx);
        }
        for (std::size_t held = 1; held <= 2 * kWindow; ++held) {
            in->set(kFlat);
            const ValuePtr scored = z->eval(ctx);
            const double score = get_value<double>(scored);
            // A ZScoreNode scores a sample against the stats from before it joined.
            if (held > kWindow) {
                ASSERT_EQ(score, 0.0) << moving << " moving samples, then " << held << " of " << kFlat;
            }
            if (held >= kWindow) {
                ASSERT_EQ(stats->mean(), kFlat) << moving << " moving samples, then " << held << " of " << kFlat;
                ASSERT_EQ(stats->variance(), 0.0) << moving << " moving samples, then " << held << " of " << kFlat;
            }
        }
    }
}

// Once a sample far larger than the rest has left the window, the stats are
// those of the samples in it.
TEST(RollingStatsWindow, ASpikeLeavesNoTraceOnceItHasLeft) {
    constexpr std::size_t kWindow = 8;
    Tracked t(kWindow);
    t.take(1e16);
    for (std::size_t i = 1; i <= 40; ++i) {
        t.take(static_cast<double>(i));
        if (i < kWindow) continue;   // 1e16 is still in the window
        const DirectStats want = directStats(t.samples);
        ASSERT_NEAR(t.stats->mean(), want.mean, 1e-12 * want.mean) << "after " << i;
        ASSERT_NEAR(t.stats->stddev(), want.stddev, 1e-12 * want.stddev) << "after " << i;
    }
}

// A sample that is not finite makes the mean not finite while it is in the
// window, and no longer: from the push that evicts it the stats are the
// window's.
TEST(RollingStatsWindow, ANonFiniteSampleCountsOnlyWhileInTheWindow) {
    constexpr std::size_t kWindow = 8;
    Tracked t(kWindow);
    for (int i = 1; i <= 60; ++i) {
        const double x = i == 6  ? std::numeric_limits<double>::quiet_NaN()
                       : i == 31 ? std::numeric_limits<double>::infinity()
                       : static_cast<double>(i);
        t.take(x);
        const bool held = std::any_of(t.samples.begin(), t.samples.end(),
                                      [](double s) { return !std::isfinite(s); });
        if (held) {
            ASSERT_FALSE(std::isfinite(t.stats->mean())) << "after " << i;
            continue;
        }
        const DirectStats want = directStats(t.samples);
        ASSERT_NEAR(t.stats->mean(), want.mean, 1e-12 * want.mean) << "after " << i;
        ASSERT_NEAR(t.stats->stddev(), want.stddev, 1e-12 * want.stddev) << "after " << i;
    }
}

// The same 64 samples give the same stats, whatever came before them: a node
// with a history of large samples and a fresh one agree to within the rounding
// of the 64 samples themselves (64 samples of at most 1 round to within
// 64·2⁻⁵³ ≈ 7e-15).
TEST(RollingStatsWindow, HistoryLeavesNoTrace) {
    constexpr std::size_t kWindow = 64;
    Tracked old(kWindow);
    Tracked fresh(kWindow);
    std::uint64_t rng = 2024;
    for (int i = 0; i < 10000; ++i) old.take(uniform01(rng) * 1e6);
    for (std::size_t i = 0; i < kWindow; ++i) {
        const double x = uniform01(rng);
        old.take(x);
        fresh.take(x);
    }
    EXPECT_NEAR(old.stats->mean(),   fresh.stats->mean(),   1e-14);
    EXPECT_NEAR(old.stats->stddev(), fresh.stats->stddev(), 1e-14);
}

// Until the window first fills nothing is evicted, and the stats are Welford's
// running mean and M2 of every sample so far, as computed here: the mean to the
// bit, and the variance to within 4 ulps, since a compiler may fuse M2's
// multiply-add in one of the two and not in the other.
TEST(RollingStatsWindow, MatchesWelfordUntilTheWindowFills) {
    constexpr std::size_t kWindow = 64;
    auto in    = alwaysFiringInput();
    auto stats = RollingStats::make("stats", in, kWindow);

    EvalContext ctx;
    std::uint64_t rng = 3;
    double mean = 0.0;
    double m2   = 0.0;
    for (std::size_t n = 1; n <= kWindow; ++n) {
        const double x = (uniform01(rng) - 0.5) * 1e3;
        pushSample(in, stats, x, ctx);
        const double delta = x - mean;
        mean += delta / static_cast<double>(n);
        m2   += delta * (x - mean);
        ASSERT_EQ(stats->mean(), mean) << "after " << n;
        if (n >= 2) {
            ASSERT_DOUBLE_EQ(stats->variance(), m2 / static_cast<double>(n - 1)) << "after " << n;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingSumNode — the sum of the window's samples alone
//
// The sum RollingSumNode publishes is computed from the samples in its window
// and from nothing else, so the rounding a sample's arithmetic left goes when
// the sample does. The input takes AlwaysChangedPolicy, so a repeated sample
// still advances the window.
// ─────────────────────────────────────────────────────────────────────────────

// Once the window holds only zeros, the sum is exactly 0, at every push. The
// zeros follow 1 to 8 samples of 0.1, 0.2, 0.3, …, so they begin at every point
// of the window's turnover.
TEST(RollingSumWindow, AWindowOfZerosReadsZero) {
    constexpr std::size_t kWindow = 4;
    for (int nonZero = 1; nonZero <= 8; ++nonZero) {
        TrackedSum t(kWindow);
        for (int i = 1; i <= nonZero; ++i) t.take(0.1 * i);
        for (std::size_t zeros = 1; zeros <= 12; ++zeros) {
            t.take(0.0);
            if (zeros < kWindow) continue;   // a sample of 0.1·i is still in the window
            ASSERT_EQ(t.sum->sum(), 0.0) << nonZero << " samples of 0.1·i, then " << zeros << " zeros";
        }
    }
}

// Samples that are all at least 0 never give a negative sum, and the window of
// zeros that ends each run reads exactly 0.
TEST(RollingSumWindow, NonNegativeSamplesNeverGiveANegativeSum) {
    constexpr std::size_t kWindow = 100;
    std::uint64_t rng = 12345;
    int negative = 0;
    int nonZeroAtEnd = 0;
    for (int run = 0; run < 2000; ++run) {
        auto in  = alwaysFiringInput();
        auto sum = RollingSumNode::make("sum", in, kWindow);
        EvalContext ctx;
        const std::uint64_t samples = 1 + splitmix64(rng) % 500;
        for (std::uint64_t i = 0; i < samples + kWindow; ++i) {
            in->set(i < samples ? uniform01(rng) * 0.02 : 0.0);
            sum->eval(ctx);
            if (sum->sum() < 0.0) ++negative;
        }
        if (sum->sum() != 0.0) ++nonZeroAtEnd;
    }
    EXPECT_EQ(negative, 0) << "pushes that read a negative sum";
    EXPECT_EQ(nonZeroAtEnd, 0) << "runs whose window of zeros did not read 0";
}

// Once a sample far larger than the rest has left the window, the sum is that of
// the samples in it, exactly: the sums of small integers are exact in a double.
TEST(RollingSumWindow, ASpikeLeavesNoTraceOnceItHasLeft) {
    constexpr std::size_t kWindow = 8;
    TrackedSum t(kWindow);
    t.take(1e16);
    for (std::size_t i = 1; i <= 40; ++i) {
        t.take(static_cast<double>(i));
        if (i < kWindow) continue;   // 1e16 is still in the window
        ASSERT_EQ(t.sum->sum(), t.windowSum()) << "after " << i;
    }
}

// A sample that is not finite makes the sum not finite while it is in the
// window, and no longer: from the push that evicts it the sum is the window's.
TEST(RollingSumWindow, ANonFiniteSampleCountsOnlyWhileInTheWindow) {
    constexpr std::size_t kWindow = 8;
    TrackedSum t(kWindow);
    for (int i = 1; i <= 60; ++i) {
        const double x = i == 6  ? std::numeric_limits<double>::quiet_NaN()
                       : i == 31 ? std::numeric_limits<double>::infinity()
                       : static_cast<double>(i);
        t.take(x);
        const bool held = std::any_of(t.samples.begin(), t.samples.end(),
                                      [](double s) { return !std::isfinite(s); });
        if (held) {
            ASSERT_FALSE(std::isfinite(t.sum->sum())) << "after " << i;
            continue;
        }
        ASSERT_EQ(t.sum->sum(), t.windowSum()) << "after " << i;
    }
}

// The same 64 samples give the same sum, whatever came before them: a node with
// a history of large samples and a fresh one agree, and both read the window's
// sum. The 64 samples lie on a 2⁻²⁰ grid in [0, 1), so every sum of them is
// exact in a double.
TEST(RollingSumWindow, HistoryLeavesNoTrace) {
    constexpr std::size_t kWindow = 64;
    TrackedSum old(kWindow);
    TrackedSum fresh(kWindow);
    std::uint64_t rng = 2024;
    for (int i = 0; i < 10000; ++i) old.take(uniform01(rng) * 1e6);
    for (std::size_t i = 0; i < kWindow; ++i) {
        const double x = static_cast<double>(splitmix64(rng) >> 44) * 0x1.0p-20;
        old.take(x);
        fresh.take(x);
    }
    EXPECT_EQ(old.sum->sum(), fresh.sum->sum());
    EXPECT_EQ(old.sum->sum(), old.windowSum());
}

// Until the window first fills nothing is evicted, and the sum is the running
// sum of every sample so far, 0.0 + x₁ + … + xₙ in that order, to the bit.
TEST(RollingSumWindow, MatchesTheRunningSumUntilTheWindowFills) {
    constexpr std::size_t kWindow = 64;
    TrackedSum t(kWindow);
    std::uint64_t rng = 3;
    double running = 0.0;
    for (std::size_t n = 1; n <= kWindow; ++n) {
        const double x = (uniform01(rng) - 0.5) * 1e3;
        t.take(x);
        running += x;
        ASSERT_EQ(t.sum->sum(), running) << "after " << n;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Alpha validation — EWMANode / EWMATickRateNode
//
// The checks throw rather than assert(), so they hold in the default build,
// which defines NDEBUG.
// ─────────────────────────────────────────────────────────────────────────────

TEST(EWMANodeAlpha, RejectsOutOfRangeAlpha) {
    auto in = Input<double>::make("in", 1.0);

    EXPECT_THROW(EWMANode::make("zero", in, 0.0),        std::invalid_argument);
    EXPECT_THROW(EWMANode::make("negative", in, -0.5),   std::invalid_argument);
    EXPECT_THROW(EWMANode::make("above_one", in, 1.5),   std::invalid_argument);
    EXPECT_THROW(EWMANode::make("nan", in,
                                std::numeric_limits<double>::quiet_NaN()),
                 std::invalid_argument);
}

TEST(EWMANodeAlpha, AcceptsBoundaryAlpha) {
    auto in = Input<double>::make("in", 1.0);

    // 1.0 is valid (pure passthrough); anything just above 0 is valid too.
    EXPECT_NO_THROW(EWMANode::make("one", in, 1.0));
    EXPECT_NO_THROW(EWMANode::make("tiny", in, 1e-9));
}

TEST(EWMANodeAlpha, MessageNamesTheOffendingNode) {
    auto in = Input<double>::make("in", 1.0);
    try {
        EWMANode::make("ew_fast", in, 2.0);
        FAIL() << "expected std::invalid_argument";
    } catch (const std::invalid_argument& e) {
        const std::string msg = e.what();
        EXPECT_NE(msg.find("ew_fast"), std::string::npos) << "actual: " << msg;
        EXPECT_NE(msg.find("alpha"),   std::string::npos) << "actual: " << msg;
    }
}

TEST(EWMATickRateNodeAlpha, RejectsOutOfRangeAlpha) {
    auto trigger = Input<double>::make("trigger", 1.0);

    EXPECT_THROW(EWMATickRateNode::make("zero", trigger, 0.0),      std::invalid_argument);
    EXPECT_THROW(EWMATickRateNode::make("negative", trigger, -1.0), std::invalid_argument);
    EXPECT_THROW(EWMATickRateNode::make("above_one", trigger, 1.1), std::invalid_argument);
    EXPECT_NO_THROW(EWMATickRateNode::make("valid", trigger, 1.0));
}

// ─────────────────────────────────────────────────────────────────────────────
// Window validation — RollingStats, RollingSumNode, ZScoreNode, OutlierGateNode
//
// A window of 0 leaves these four nothing to take a mean, a sum or a spread of.
// make() throws std::invalid_argument for it, naming the node and the window. It
// is a throw and not an assert(), so it holds in the default build, which defines
// NDEBUG.
//
// ZScoreNode and OutlierGateNode build the RollingStats they own from the window.
// They check before they build it, so the message names the node the caller built
// and not that RollingStats.
//
// RollingMinMaxNode, WindowNode and DelayNode build and evaluate with a window of
// 0. A delay of 0 passes each sample through.
// ─────────────────────────────────────────────────────────────────────────────
namespace {

constexpr std::size_t kNoWindow = 0;

/// `make(name, upstream, window)` builds the node under test, and `kind` is its
/// class name as its message spells it.
template <typename Make>
void expectRejectsAWindowOfZero(const std::string& kind, const Make& make) {
    auto in = Input<double>::make("in", 0.0);
    try {
        static_cast<void>(make("rejected", in, kNoWindow));
        FAIL() << kind << "::make() accepted a window of 0";
    } catch (const std::invalid_argument& e) {
        const std::string msg = e.what();
        EXPECT_TRUE(msg.starts_with(kind + " 'rejected': ")) << "actual: " << msg;
        EXPECT_NE(msg.find("window must be at least 1"), std::string::npos)
            << "actual: " << msg;
    }
}

}  // namespace

TEST(WindowOfZero, RollingStatsIsRejected) {
    expectRejectsAWindowOfZero(
        "RollingStats",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return RollingStats::make(name, in, window);
        });
}

TEST(WindowOfZero, RollingSumNodeIsRejected) {
    expectRejectsAWindowOfZero(
        "RollingSumNode",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return RollingSumNode::make(name, in, window);
        });
}

TEST(WindowOfZero, ZScoreNodeIsRejected) {
    expectRejectsAWindowOfZero(
        "ZScoreNode",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return ZScoreNode::make(name, in, window);
        });
}

TEST(WindowOfZero, OutlierGateNodeIsRejected) {
    expectRejectsAWindowOfZero(
        "OutlierGateNode",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return OutlierGateNode::make(name, in, window);
        });
}

TEST(WindowOfZero, RollingMinMaxNodeWindowNodeAndDelayNodeEvaluate) {
    auto in      = Input<double>::make("in", 0.0);
    auto minmax  = RollingMinMaxNode::make("minmax", in, kNoWindow);
    auto window  = WindowNode<double>::make("window", in, kNoWindow);
    auto through = DelayNode<double>::make("through", in, kNoWindow);

    EvalContext ctx;
    for (const double x : {1.0, 2.0, 3.0}) {
        in->set(x);
        EXPECT_NO_THROW(minmax->eval(ctx));
        EXPECT_NO_THROW(window->eval(ctx));
        EXPECT_DOUBLE_EQ(get_value<double>(through->eval(ctx)), x);
    }
}

// A window of 1 is the smallest the four take. Each holds the latest sample alone:
// the mean and the sum are that sample, there is no spread to score it against, and
// the gate passes it.
TEST(WindowOfOne, EachOfTheFourEvaluatesAtTheLatestSample) {
    auto in    = Input<double>::make("in", 0.0);
    auto stats = RollingStats::make("stats", in, 1);
    auto sum   = RollingSumNode::make("sum", in, 1);
    auto score = ZScoreNode::make("score", in, 1);
    auto gate  = OutlierGateNode::make("gate", in, 1);

    EvalContext ctx;
    for (const double x : {1.0, 2.0, 3.0}) {
        in->set(x);
        EXPECT_DOUBLE_EQ(get_value<double>(stats->eval(ctx)), x);
        EXPECT_DOUBLE_EQ(get_value<double>(sum->eval(ctx)), x);
        EXPECT_DOUBLE_EQ(get_value<double>(score->eval(ctx)), 0.0);
        EXPECT_DOUBLE_EQ(get_value<double>(gate->eval(ctx)), x);
        EXPECT_FALSE(gate->lastWasOutlier());
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Window validation — a window of SIZE_MAX
//
// RollingStats, RollingSumNode and RollingMinMaxNode size their ring buffers at
// one more than the window, and DelayNode at one more than the delay. For
// SIZE_MAX that size wraps to 0, so make() throws std::invalid_argument for it,
// naming the node, as it does for a window of 0. ZScoreNode and OutlierGateNode
// check before they build the RollingStats they own, so the message names the
// node the caller built and not that RollingStats.
//
// A smaller window too large to hold is refused in make() by the buffer's
// allocation: one below SIZE_MAX asks for a buffer of SIZE_MAX, more than a
// std::vector holds, and the vector throws std::length_error before it
// allocates. So no window is accepted that fails at an evaluation.
//
// WindowNode keeps a std::deque with no spare slot. SIZE_MAX is a window it
// never fills.
// ─────────────────────────────────────────────────────────────────────────────
namespace {

constexpr std::size_t kSizeMax = std::numeric_limits<std::size_t>::max();

/// `make(name, upstream, window)` builds the node under test. `kind` is its class
/// name and `argument` the name of its window, as its message spells them.
template <typename Make>
void expectRejectsAWindowOfSizeMax(const std::string& kind, const std::string& argument,
                                   const Make& make) {
    auto in = Input<double>::make("in", 0.0);
    try {
        static_cast<void>(make("rejected", in, kSizeMax));
        FAIL() << kind << "::make() accepted a " << argument << " of SIZE_MAX";
    } catch (const std::invalid_argument& e) {
        const std::string msg = e.what();
        EXPECT_TRUE(msg.starts_with(kind + " 'rejected': ")) << "actual: " << msg;
        EXPECT_NE(msg.find(argument + " must be less than SIZE_MAX"), std::string::npos)
            << "actual: " << msg;
    }
}

}  // namespace

TEST(WindowOfSizeMax, RollingStatsIsRejected) {
    expectRejectsAWindowOfSizeMax(
        "RollingStats", "window",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return RollingStats::make(name, in, window);
        });
}

TEST(WindowOfSizeMax, RollingSumNodeIsRejected) {
    expectRejectsAWindowOfSizeMax(
        "RollingSumNode", "window",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return RollingSumNode::make(name, in, window);
        });
}

TEST(WindowOfSizeMax, RollingMinMaxNodeIsRejected) {
    expectRejectsAWindowOfSizeMax(
        "RollingMinMaxNode", "window",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return RollingMinMaxNode::make(name, in, window);
        });
}

TEST(WindowOfSizeMax, DelayNodeIsRejected) {
    expectRejectsAWindowOfSizeMax(
        "DelayNode", "delay",
        [](const std::string& name, const NodePtr& in, std::size_t delay) {
            return DelayNode<double>::make(name, in, delay);
        });
}

TEST(WindowOfSizeMax, ZScoreNodeIsRejected) {
    expectRejectsAWindowOfSizeMax(
        "ZScoreNode", "window",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return ZScoreNode::make(name, in, window);
        });
}

TEST(WindowOfSizeMax, OutlierGateNodeIsRejected) {
    expectRejectsAWindowOfSizeMax(
        "OutlierGateNode", "window",
        [](const std::string& name, const NodePtr& in, std::size_t window) {
            return OutlierGateNode::make(name, in, window);
        });
}

TEST(WindowOfSizeMax, WindowNodeHoldsEverySample) {
    auto in     = Input<double>::make("in", 0.0);
    auto window = WindowNode<double>::make("window", in, kSizeMax);

    EvalContext ctx;
    for (const double x : {1.0, 2.0, 3.0}) {
        in->set(x);
        EXPECT_NO_THROW(window->eval(ctx));
    }
    EXPECT_EQ(window->window(), (std::deque<double>{1.0, 2.0, 3.0}));
    EXPECT_FALSE(window->full());
}

// One below SIZE_MAX, the buffer the node asks for is SIZE_MAX, more than a
// std::vector holds. ZScoreNode and OutlierGateNode pass the window to the
// RollingStats they build, whose buffer refuses it.
TEST(WindowOneBelowSizeMax, EachOfTheSixIsRefusedByItsBuffer) {
    auto in = Input<double>::make("in", 0.0);
    constexpr std::size_t kBelow = kSizeMax - 1;

    EXPECT_THROW(static_cast<void>(RollingStats::make("stats", in, kBelow)), std::length_error);
    EXPECT_THROW(static_cast<void>(RollingSumNode::make("sum", in, kBelow)), std::length_error);
    EXPECT_THROW(static_cast<void>(RollingMinMaxNode::make("minmax", in, kBelow)), std::length_error);
    EXPECT_THROW(static_cast<void>(DelayNode<double>::make("delay", in, kBelow)), std::length_error);
    EXPECT_THROW(static_cast<void>(ZScoreNode::make("score", in, kBelow)), std::length_error);
    EXPECT_THROW(static_cast<void>(OutlierGateNode::make("gate", in, kBelow)), std::length_error);
}

// ─────────────────────────────────────────────────────────────────────────────
// Every IWindowed::windowStatusNode() must be InvalidationMode::Eager: its
// functor reads filled() off the captured node, and filled() advances while that
// node's value, the declared input, sits still. The note above the
// implementations in dag_timeseries.inl has the reason in full.
//
// The mode is read off each companion. The behaviour is a run of zeros through an
// AlwaysChangedPolicy input: every push dirties the node and the value it
// publishes stays put, so a Lazy companion reads "nothing moved" and stops
// following the window. Zeros, because the running sum of any other constant
// moves while the window fills. A Lazy companion built by hand with the shipped
// functor gets the same run as a control: it must fall behind, or the run pins
// nothing.
//
// WindowNode has no behavioural run. Its policy is AlwaysChangedPolicy, so its
// value counts as changed on every evaluation and a Lazy companion recomputes
// whenever filled() advances: no run tells the two apart. The mode check alone
// pins it.
// ─────────────────────────────────────────────────────────────────────────────
namespace {

constexpr std::size_t kStatusWindow = 4;

template <typename T>
std::shared_ptr<Input<T>> alwaysChangedInput(T initial) {
    return Input<T>::make("in", std::move(initial), std::make_shared<AlwaysChangedPolicy>());
}

void expectEager(const NodePtr& companion) {
    // invalidationMode() is on NodeBase, not INode: INode gets no virtual for a
    // read-only accessor.
    const auto asBase = std::dynamic_pointer_cast<NodeBase>(companion);
    ASSERT_TRUE(asBase);
    EXPECT_EQ(asBase->invalidationMode(), InvalidationMode::Eager)
        << "windowStatusNode() must build its companion Eager";
}

struct StatusAt {
    WindowStatus first;   // after the first push
    WindowStatus last;    // after the kStatusWindow-th
};

StatusAt feedZeros(const std::shared_ptr<Input<double>>& in, const NodePtr& status) {
    EvalContext ctx;
    StatusAt at;
    for (std::size_t push = 1; push <= kStatusWindow; ++push) {
        in->set(0.0);
        at.last = get_value<WindowStatus>(status->eval(ctx));
        if (push == 1) { at.first = at.last; }
    }
    return at;
}

/// A companion built as the shipped ones are, except Lazy.
template <typename In, typename Node>
NodePtr lazyCompanion(const std::shared_ptr<Node>& node) {
    return ComputeNode<WindowStatus, In>::make(
        node->name() + ".lazyStatus",
        std::make_tuple(std::static_pointer_cast<INode>(node)),
        [node](const In&) -> WindowStatus { return { node->capacity(), node->filled() }; },
        InvalidationMode::Lazy);
}

/// `make` builds the node under test on its input; `In` is that node's value type.
template <typename In, typename Make>
void expectCompanionFollowsTheWindow(const Make& make) {
    {
        auto in   = alwaysChangedInput(0.0);
        auto node = make(in);
        const NodePtr status = node->windowStatusNode();
        expectEager(status);
        const StatusAt at = feedZeros(in, status);
        EXPECT_EQ(at.first.filled, 1u);
        EXPECT_EQ(at.last.filled, kStatusWindow)
            << "the status must follow the window as it fills";
        EXPECT_EQ(at.last.capacity, kStatusWindow);
    }
    {   // The control.
        auto in   = alwaysChangedInput(0.0);
        auto node = make(in);
        const StatusAt at = feedZeros(in, lazyCompanion<In>(node));
        EXPECT_EQ(at.last.filled, at.first.filled)
            << "a Lazy companion must fall behind on this run, or the run pins nothing";
    }
}

}  // namespace

TEST(WindowStatusCompanion, RollingStats) {
    expectCompanionFollowsTheWindow<double>([](const NodePtr& in) {
        return RollingStats::make("stats", in, kStatusWindow);
    });
}

TEST(WindowStatusCompanion, RollingSumNode) {
    expectCompanionFollowsTheWindow<double>([](const NodePtr& in) {
        return RollingSumNode::make("sum", in, kStatusWindow);
    });
}

TEST(WindowStatusCompanion, RollingMinMaxNode) {
    expectCompanionFollowsTheWindow<std::pair<double, double>>([](const NodePtr& in) {
        return RollingMinMaxNode::make("minmax", in, kStatusWindow);
    });
}

TEST(WindowStatusCompanion, DelayNode) {
    expectCompanionFollowsTheWindow<double>([](const NodePtr& in) {
        return DelayNode<double>::make("delay", in, kStatusWindow - 1);
    });
}

TEST(WindowStatusCompanion, WindowNode) {
    auto in  = alwaysChangedInput(0.0);
    auto win = WindowNode<double>::make("window", in, kStatusWindow);
    expectEager(win->windowStatusNode());
}

// ─────────────────────────────────────────────────────────────────────────────
// Every dag::ts node, registered as an engine output: an unchanged value fires
// no callback.
//
// The engine detects change by ValuePtr identity, so a node must keep its cached
// pointer when its equality policy says the value is unchanged. One that rebinds
// it fires on every dirty cycle.
//
// Each node sits on an AlwaysChangedPolicy input, so that every cycle dirties
// it, and is fed values that leave its output unchanged once warm. It must fire
// exactly once on the first cycle, which delivers the initial value, and not at
// all once its value has settled.
// ─────────────────────────────────────────────────────────────────────────────
namespace {

constexpr int kWarmCycles   = 10;   // longer than any node below takes to settle
constexpr int kSteadyCycles = 20;

struct OutputCallbacks {
    int first  = 0;   // on the first cycle
    int warm   = 0;   // over the rest of the warm-up
    int steady = 0;   // over kSteadyCycles once settled
};

/// Registers `node` as an engine output, then runs a first cycle, the warm-up
/// and the steady phase, calling `feed` before every cycle to dirty the node.
template <typename Out>
OutputCallbacks countOutputCallbacks(const NodePtr& node, const std::function<void()>& feed) {
    async::Engine engine;
    OutputCallbacks n;
    int* phase = &n.first;
    engine.addOutput<Out>(node, [&phase](const Out&) { ++*phase; });

    feed();
    engine.step();
    phase = &n.warm;
    for (int i = 0; i < kWarmCycles; ++i) { feed(); engine.step(); }
    phase = &n.steady;
    for (int i = 0; i < kSteadyCycles; ++i) { feed(); engine.step(); }
    return n;
}

void expectFiresOnlyOnChange(const OutputCallbacks& n) {
    EXPECT_EQ(n.first, 1) << "the first cycle must deliver the initial value";
    EXPECT_EQ(n.steady, 0) << "fired " << n.steady << " times in " << kSteadyCycles
                           << " dirty cycles with an unchanged value";
}

}  // namespace

TEST(UnchangedStatefulOutput, RollingStats) {
    auto in = alwaysChangedInput(5.0);
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        RollingStats::make("stats", in, 4), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, RollingSumNode) {
    auto in = alwaysChangedInput(5.0);   // 5, 10, 15, then 20 for good
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        RollingSumNode::make("sum", in, 4), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, RollingMinMaxNode) {
    auto in = alwaysChangedInput(5.0);
    expectFiresOnlyOnChange(countOutputCallbacks<std::pair<double, double>>(
        RollingMinMaxNode::make("minmax", in, 4), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, EWMANode) {
    auto in = alwaysChangedInput(5.0);   // alpha 0.5: 0.5*5 + 0.5*5 is exactly 5
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        EWMANode::make("ewma", in, 0.5), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, EWMATickRateNode) {
    auto in = alwaysChangedInput(5.0);   // alpha 1: the rate is 1.0 from the start
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        EWMATickRateNode::make("rate", in, 1.0), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, DeltaNode) {
    auto in = alwaysChangedInput(5.0);
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        DeltaNode<double>::make("delta", in), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, DelayNode) {
    auto in = alwaysChangedInput(5.0);   // 0 while it fills, then 5 for good
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        DelayNode<double>::make("delay", in, 3), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, ThresholdNode) {
    auto in = alwaysChangedInput(0.0);   // distinct inputs, all below the level
    int i = 0;
    expectFiresOnlyOnChange(countOutputCallbacks<bool>(
        ThresholdNode<double>::make("thr", in, 100.0),
        [&] { in->set(static_cast<double>(++i)); }));
}

TEST(UnchangedStatefulOutput, ZScoreNode) {
    auto in = alwaysChangedInput(5.0);   // no spread, so z is 0
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        ZScoreNode::make("z", in, 8), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, OutlierGateNode) {
    auto in = alwaysChangedInput(5.0);   // never an outlier, so it passes 5 through
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        OutlierGateNode::make("gate", in, 8, 3.0), [&] { in->set(5.0); }));
}

TEST(UnchangedStatefulOutput, RateLimiterNode) {
    auto in = alwaysChangedInput(5.0);   // 5, 6, 7, 5, ...: every move is below minDelta
    int i = 0;
    expectFiresOnlyOnChange(countOutputCallbacks<double>(
        RateLimiterNode<double>::make("limiter", in, 10.0),
        [&] { in->set(5.0 + (i++ % 3)); }));
}

TEST(UnchangedStatefulOutput, DebounceCountNode) {
    auto in = alwaysChangedInput(false);
    expectFiresOnlyOnChange(countOutputCallbacks<bool>(
        DebounceCountNode::make("debounce", in, 3), [&] { in->set(false); }));
}

TEST(UnchangedStatefulOutput, LatchedDebounceNode) {
    auto in = alwaysChangedInput(false);   // nullopt throughout
    expectFiresOnlyOnChange(countOutputCallbacks<std::optional<bool>>(
        LatchedDebounceNode::make("latch", in, 3), [&] { in->set(false); }));
}

// The control. WindowNode's policy is AlwaysChangedPolicy, so an unchanged
// window still publishes on every evaluation, and its callback still fires.
TEST(UnchangedStatefulOutput, WindowNodeStillFiresUnderAlwaysChangedPolicy) {
    auto in = alwaysChangedInput(5.0);
    const auto n = countOutputCallbacks<std::deque<double>>(
        WindowNode<double>::make("window", in, 4), [&] { in->set(5.0); });
    EXPECT_EQ(n.first, 1);
    EXPECT_EQ(n.steady, kSteadyCycles)
        << "AlwaysChangedPolicy publishes on every evaluation";
}

// ─────────────────────────────────────────────────────────────────────────────
// PresentSamples — a RollingStats built with Samples::Present
//
// The upstream gives a std::optional<double>, and an evaluation that finds it
// empty is not a sample: the window, the stats and the published value stay as
// they were. The input takes AlwaysChangedPolicy, so every set() reaches the
// window, an empty one and a repeated value included.
// ─────────────────────────────────────────────────────────────────────────────
namespace {

using Sample = std::optional<double>;

/// A Present window beside an Every one that is fed the present samples alone.
struct PresentAndEvery {
    explicit PresentAndEvery(std::size_t window)
        : in(alwaysChangedInput<Sample>(std::nullopt)),
          present(RollingStats::make("present", in, window, nullptr, Samples::Present)),
          plainIn(alwaysChangedInput(0.0)),
          every(RollingStats::make("every", plainIn, window)) {}

    void take(const Sample& x) {
        in->set(x);
        present->eval(ctx);
        if (!x.has_value()) return;
        plainIn->set(*x);
        every->eval(ctx);
    }

    std::shared_ptr<Input<Sample>> in;
    RollingStatsPtr                present;
    InputPtr<double>               plainIn;
    RollingStatsPtr                every;
    EvalContext                    ctx;
};

}  // namespace

TEST(PresentSamples, AnEmptyEvaluationTakesNoSample) {
    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto stats = RollingStats::make("stats", in, 4, nullptr, Samples::Present);
    EvalContext ctx;

    const std::vector<Sample>      feed{std::nullopt, 2.0, std::nullopt, 4.0};
    const std::vector<std::size_t> counts{0, 1, 1, 2};
    const std::vector<double>      means{0.0, 2.0, 2.0, 3.0};
    for (std::size_t i = 0; i < feed.size(); ++i) {
        SCOPED_TRACE(i);
        in->set(feed[i]);
        const ValuePtr value = stats->eval(ctx);
        EXPECT_EQ(get_value<double>(value), means[i]);
        EXPECT_EQ(stats->mean(), means[i]);
        EXPECT_EQ(stats->count(), counts[i]);
        EXPECT_EQ(stats->filled(), counts[i]);
        EXPECT_FALSE(stats->dirty());
    }
    const std::optional<double> newest = stats->newestSample();
    if (!newest.has_value()) FAIL() << "the window holds two samples";
    else { EXPECT_EQ(*newest, 4.0); }
}

// With empties before, between and after them, the present samples give the
// stats an Every window gives the same samples, to the bit, at every step.
TEST(PresentSamples, TheStatsAreOfThePresentSamplesAlone) {
    constexpr std::size_t kWindow = 5;
    PresentAndEvery both(kWindow);
    for (int i = 0; i < 3; ++i) both.take(std::nullopt);
    std::uint64_t rng = 2024;
    for (std::size_t push = 1; push <= kWindow + 3; ++push) {
        SCOPED_TRACE(push);
        both.take(uniform01(rng));
        if (push % 2 == 0) both.take(std::nullopt);
        EXPECT_EQ(both.present->mean(),       both.every->mean());
        EXPECT_EQ(both.present->variance(),   both.every->variance());
        EXPECT_EQ(both.present->prevMean(),   both.every->prevMean());
        EXPECT_EQ(both.present->prevStddev(), both.every->prevStddev());
        EXPECT_EQ(both.present->count(),      both.every->count());
    }
}

// The window evicts by present samples: two more than the window, with an
// empty evaluation after each, leave the newest `window` of them.
TEST(PresentSamples, EvictionCountsPresentSamplesOnly) {
    constexpr std::size_t kWindow = 3;
    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto stats = RollingStats::make("stats", in, kWindow, nullptr, Samples::Present);
    EvalContext ctx;
    for (const double x : {1.0, 2.0, 3.0, 4.0, 5.0}) {
        in->set(x);
        stats->eval(ctx);
        in->set(std::nullopt);
        stats->eval(ctx);
    }
    EXPECT_EQ(stats->count(), kWindow);
    EXPECT_EQ(stats->mean(), 4.0);   // 3, 4, 5
}

TEST(PresentSamples, AnEqualPresentSampleIsStillASample) {
    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto stats = RollingStats::make("stats", in, 4, nullptr, Samples::Present);
    EvalContext ctx;
    in->set(7.0);
    stats->eval(ctx);
    in->set(7.0);
    stats->eval(ctx);
    EXPECT_EQ(stats->count(), 2u);
}

TEST(PresentSamples, BeforeItsFirstSampleTheValueIsZeroAndTheCountIsZero) {
    auto in     = alwaysChangedInput<Sample>(std::nullopt);
    auto stats  = RollingStats::make("stats", in, 4, nullptr, Samples::Present);
    auto status = stats->windowStatusNode();
    EvalContext ctx;
    const ValuePtr value = stats->eval(ctx);
    ASSERT_TRUE(value);
    EXPECT_EQ(get_value<double>(value), 0.0);
    EXPECT_EQ(stats->count(), 0u);
    const ValuePtr st = status->eval(ctx);
    EXPECT_EQ(get_value<WindowStatus>(st).filled, 0u);
    EXPECT_FALSE(stats->newestSample().has_value());
}

// An output callback fires for the first value, the 0.0 of no samples, and then
// once for each present sample that moves the mean. A Lazy consumer's functor
// runs as often.
TEST(PresentSamples, AnEmptyEvaluationPublishesNothing) {
    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto stats = RollingStats::make("stats", in, 8, nullptr, Samples::Present);
    int lazyRuns = 0;
    auto lazy = ComputeNode<double, double>::make(
        "lazy", std::make_tuple(std::static_pointer_cast<INode>(stats)),
        [&lazyRuns](const double& mean) { ++lazyRuns; return mean; },
        InvalidationMode::Lazy);

    async::Engine engine;
    int statsCallbacks = 0;
    engine.addOutput<double>(stats, [&](const double&) { ++statsCallbacks; });
    engine.addOutput<double>(lazy, [](const double&) {});

    const std::vector<Sample> feed{
        std::nullopt, std::nullopt, 1.0, std::nullopt, 2.0, std::nullopt, std::nullopt, 4.0};
    int present = 0;
    for (const Sample& x : feed) {
        in->set(x);
        engine.step();
        if (x.has_value()) ++present;
        EXPECT_EQ(statsCallbacks, 1 + present);
        EXPECT_EQ(lazyRuns, 1 + present);
    }
}

// The companion's `filled` stands still over an empty evaluation, and reads
// full after `window` present samples, however many empties came between.
TEST(PresentSamples, TheStatusFollowsThePresentSamples) {
    auto in     = alwaysChangedInput<Sample>(std::nullopt);
    auto stats  = RollingStats::make("stats", in, kStatusWindow, nullptr, Samples::Present);
    auto status = stats->windowStatusNode();
    EvalContext ctx;
    const auto statusNow = [&] {
        const ValuePtr v = status->eval(ctx);
        return get_value<WindowStatus>(v);
    };
    for (std::size_t sample = 1; sample <= kStatusWindow; ++sample) {
        SCOPED_TRACE(sample);
        for (int empty = 0; empty < 3; ++empty) {
            in->set(std::nullopt);
            EXPECT_EQ(statusNow().filled, sample - 1);
            EXPECT_FALSE(statusNow().full());
        }
        in->set(0.0);   // a zero is a sample
        EXPECT_EQ(statusNow().filled, sample);
    }
    EXPECT_TRUE(statusNow().full());
}

// ── State ───────────────────────────────────────────────────────────────────

namespace {

RollingStatsPtr presentWindow(const NodePtr& in, std::size_t window) {
    return RollingStats::make("stats", in, window, nullptr, Samples::Present);
}

void feedPresent(const std::shared_ptr<Input<Sample>>& in, const RollingStatsPtr& stats,
                 const std::vector<Sample>& samples, EvalContext& ctx) {
    for (const Sample& x : samples) {
        in->set(x);
        stats->eval(ctx);
    }
}

void expectSameStats(const RollingStatsPtr& a, const RollingStatsPtr& b) {
    EXPECT_EQ(a->mean(),       b->mean());
    EXPECT_EQ(a->variance(),   b->variance());
    EXPECT_EQ(a->prevMean(),   b->prevMean());
    EXPECT_EQ(a->prevStddev(), b->prevStddev());
    EXPECT_EQ(a->count(),      b->count());
}

}  // namespace

// A window saved between samples and empties, and restored into a new node,
// goes on as the one that was never saved does: the same stats, to the bit, at
// every later step, across the eviction and the flip.
TEST(PresentSamples, ARestoredWindowContinuesAsTheOneNeverSaved) {
    constexpr std::size_t kWindow = 4;
    const std::vector<Sample> before{std::nullopt, 0.25, std::nullopt, 0.5, 0.125, std::nullopt};
    const std::vector<Sample> after{std::nullopt, 2.0, 0.75, std::nullopt, 1.5, 3.0, 0.0625};
    EvalContext ctx;

    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto saved = presentWindow(in, kWindow);
    feedPresent(in, saved, before, ctx);
    InMemoryStateStore store;
    store.save({saved});

    auto freshIn  = alwaysChangedInput<Sample>(std::nullopt);
    auto restored = presentWindow(freshIn, kWindow);
    ASSERT_TRUE(store.restore({restored}));
    expectSameStats(restored, saved);

    for (std::size_t i = 0; i < after.size(); ++i) {
        SCOPED_TRACE(i);
        feedPresent(in, saved, {after[i]}, ctx);
        feedPresent(freshIn, restored, {after[i]}, ctx);
        expectSameStats(restored, saved);
        const ValuePtr a = saved->eval(ctx);
        const ValuePtr b = restored->eval(ctx);
        EXPECT_EQ(get_value<double>(b), get_value<double>(a));
    }
}

// A snapshot does not say which form saved it: the samples in a window are
// samples. One saved by an Every window restores into a Present one, and the
// reverse.
TEST(PresentSamples, ASnapshotOfEitherFormRestoresIntoTheOther) {
    EvalContext ctx;
    InMemoryStateStore fromEvery;
    {
        auto in    = alwaysChangedInput(0.0);
        auto every = RollingStats::make("stats", in, 4);
        for (const double x : {1.0, 2.0, 3.0}) pushSample(in, every, x, ctx);
        fromEvery.save({every});
    }
    auto optIn   = alwaysChangedInput<Sample>(std::nullopt);
    auto present = presentWindow(optIn, 4);
    ASSERT_TRUE(fromEvery.restore({present}));
    feedPresent(optIn, present, {std::nullopt}, ctx);
    EXPECT_EQ(present->count(), 3u);
    EXPECT_EQ(present->mean(), 2.0);
    feedPresent(optIn, present, {6.0}, ctx);
    EXPECT_EQ(present->count(), 4u);
    EXPECT_EQ(present->mean(), 3.0);

    InMemoryStateStore fromPresent;
    fromPresent.save({present});
    auto in    = alwaysChangedInput(0.0);
    auto every = RollingStats::make("stats", in, 4);
    ASSERT_TRUE(fromPresent.restore({every}));
    pushSample(in, every, 9.0, ctx);   // evicts the 1
    EXPECT_EQ(every->count(), 4u);
    EXPECT_EQ(every->mean(), 5.0);     // 2, 3, 6, 9
}

// A restored window whose first evaluations find no sample goes on holding the
// restored mean and count, and publishes that mean.
TEST(PresentSamples, ARestoredWindowThatFindsNoSampleHoldsItsRestoredStats) {
    EvalContext ctx;
    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto saved = presentWindow(in, 4);
    feedPresent(in, saved, {3.0, std::nullopt, 5.0}, ctx);
    InMemoryStateStore store;
    store.save({saved});

    auto freshIn  = alwaysChangedInput<Sample>(std::nullopt);
    auto restored = presentWindow(freshIn, 4);
    ASSERT_TRUE(store.restore({restored}));
    for (int i = 0; i < 3; ++i) {
        freshIn->set(std::nullopt);
        const ValuePtr value = restored->eval(ctx);
        ASSERT_TRUE(value);
        EXPECT_EQ(get_value<double>(value), 4.0);
        EXPECT_EQ(restored->count(), 2u);
    }
    feedPresent(freshIn, restored, {10.0}, ctx);
    EXPECT_EQ(restored->count(), 3u);
    EXPECT_EQ(restored->mean(), 6.0);
}

// A window saved before any sample restores as a new one: 0.0 over an empty
// evaluation, and its first present sample is its first.
TEST(PresentSamples, AWindowRestoredEmptyIsANewWindow) {
    EvalContext ctx;
    auto in    = alwaysChangedInput<Sample>(std::nullopt);
    auto saved = presentWindow(in, 4);
    feedPresent(in, saved, {std::nullopt, std::nullopt}, ctx);
    InMemoryStateStore store;
    store.save({saved});

    auto freshIn  = alwaysChangedInput<Sample>(std::nullopt);
    auto restored = presentWindow(freshIn, 4);
    ASSERT_TRUE(store.restore({restored}));
    freshIn->set(std::nullopt);
    const ValuePtr empty = restored->eval(ctx);
    ASSERT_TRUE(empty);
    EXPECT_EQ(get_value<double>(empty), 0.0);
    EXPECT_EQ(restored->count(), 0u);
    feedPresent(freshIn, restored, {7.0}, ctx);
    EXPECT_EQ(restored->count(), 1u);
    EXPECT_EQ(restored->mean(), 7.0);
}

TEST(PresentSamples, AnEveryWindowReadsADoubleAsBefore) {
    auto in    = alwaysChangedInput(0.0);
    auto stats = RollingStats::make("stats", in, 4);
    EXPECT_EQ(stats->samples(), Samples::Every);
    EvalContext ctx;
    in->set(3.0);
    stats->eval(ctx);
    in->set(5.0);
    stats->eval(ctx);
    EXPECT_EQ(stats->mean(), 4.0);
    EXPECT_EQ(stats->count(), 2u);

    auto optIn   = alwaysChangedInput<Sample>(std::nullopt);
    auto present = RollingStats::make("present", optIn, 4, nullptr, Samples::Present);
    EXPECT_EQ(present->samples(), Samples::Present);
}

int main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
