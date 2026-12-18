// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once

#include "flywheel/dag_timeseries.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace stateful_node_rows {

struct StatefulSubject {
    dag::StatefulNodePtr node;
    std::function<dag::ValuePtr(int)> push;
    bool (*same)(const dag::ValuePtr&, const dag::ValuePtr&);
};

struct StatefulNodeRow {
    std::string name;
    bool integral;
    std::vector<std::size_t> sizes;
    StatefulSubject (*make)(const std::string&, std::size_t);
};

template<typename T>
bool sameValue(const dag::ValuePtr& a, const dag::ValuePtr& b) {
    const T& x = dag::get_value<T>(a);
    const T& y = dag::get_value<T>(b);
    if constexpr (std::is_floating_point_v<T>) {
        return x == y || (std::isnan(x) && std::isnan(y));
    } else {
        return x == y;
    }
}

template<typename T>
auto firingInput(const std::string& name) {
    return dag::Input<T>::make(name, T{}, std::make_shared<dag::AlwaysChangedPolicy>());
}

template<typename T>
T sample(int k) {
    if constexpr (std::is_same_v<T, bool>) {
        return k % 5 != 0;
    } else if constexpr (std::is_integral_v<T>) {
        // Adjacent differences and their absolute values must fit, including at wraparound.
        constexpr std::array<T, 6> cycle{0, std::numeric_limits<T>::max(), 0,
                                          -1, std::numeric_limits<T>::lowest(), -1};
        return cycle[static_cast<std::size_t>(k - 1) % cycle.size()];
    } else {
        return 1.5 * k + (k % 3);
    }
}

template<typename Out, typename In, typename Make>
StatefulNodeRow row(std::string name, std::vector<std::size_t> sizes, Make) {
    return {std::move(name), std::is_integral_v<In> && !std::is_same_v<In, bool>,
            std::move(sizes), [](const std::string& n, std::size_t size) -> StatefulSubject {
        auto in = firingInput<In>(n + ".input");
        auto node = Make{}(n, in, size);
        return {node, [in, node](int k) {
            in->set(sample<In>(k));
            dag::EvalContext ctx;
            return node->eval(ctx);
        }, &sameValue<Out>};
    }};
}

inline std::vector<StatefulNodeRow> everyStatefulNode() {
    using namespace dag::ts;
    using I = std::int64_t;
    return {
        row<std::deque<double>, double>("WindowNode<double>", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return WindowNode<double>::make(n, in, s); }),
        row<std::deque<I>, I>("WindowNode<int64_t>", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return WindowNode<I>::make(n, in, s); }),
        row<double, double>("RollingStats", {1, 3}, [](const auto& n, const auto& in, auto s) {
            return RollingStats::make(n, in, s); }),
        row<double, double>("RollingSumNode", {1, 3}, [](const auto& n, const auto& in, auto s) {
            return RollingSumNode::make(n, in, s); }),
        row<std::pair<double, double>, double>("RollingMinMaxNode", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return RollingMinMaxNode::make(n, in, s); }),
        row<double, double>("EWMANode", {1}, [](const auto& n, const auto& in, auto) {
            return EWMANode::make(n, in, 0.5); }),
        row<double, double>("EWMATickRateNode", {1}, [](const auto& n, const auto& in, auto) {
            return EWMATickRateNode::make(n, in, 0.25); }),
        row<double, double>("DeltaNode<double>", {1}, [](const auto& n, const auto& in, auto) {
            return DeltaNode<double>::make(n, in); }),
        row<I, I>("DeltaNode<int64_t>", {1}, [](const auto& n, const auto& in, auto) {
            return DeltaNode<I>::make(n, in); }),
        row<bool, double>("ThresholdNode", {1}, [](const auto& n, const auto& in, auto) {
            return ThresholdNode<double>::make(n, in, 6.0, ThresholdNode<double>::Direction::Above); }),
        row<double, double>("ZScoreNode", {1, 3}, [](const auto& n, const auto& in, auto s) {
            return ZScoreNode::make(n, in, s); }),
        row<double, double>("OutlierGateNode", {1, 3}, [](const auto& n, const auto& in, auto s) {
            return OutlierGateNode::make(n, in, s, 1.0); }),
        row<double, double>("RateLimiterNode<double>", {1}, [](const auto& n, const auto& in, auto) {
            return RateLimiterNode<double>::make(n, in, 1.0); }),
        row<I, I>("RateLimiterNode<int64_t>", {1}, [](const auto& n, const auto& in, auto) {
            return RateLimiterNode<I>::make(n, in, 1); }),
        row<bool, bool>("DebounceCountNode", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return DebounceCountNode::make(n, in, s); }),
        row<std::optional<bool>, bool>("LatchedDebounceNode", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return LatchedDebounceNode::make(n, in, s); }),
        row<double, double>("DelayNode<double>", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return DelayNode<double>::make(n, in, s); }),
        row<I, I>("DelayNode<int64_t>", {0, 1, 3}, [](const auto& n, const auto& in, auto s) {
            return DelayNode<I>::make(n, in, s); })
    };
}

} // namespace stateful_node_rows
