// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_aad_temporal.inl — implementation of dag_aad_temporal.hpp declarations.
// Included at the bottom of dag_aad_temporal.hpp; never include this file directly.

#pragma once

#include "dag_timeseries.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <stdexcept>
#include <string>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dag::aad {

// ─────────────────────────────────────────────────────────────────────────────
// TemporalTangentNode
// ─────────────────────────────────────────────────────────────────────────────

struct TemporalTangentNode::TrackingState {
    // All seeds specify one direction. Keep the barrier with the derivative
    // so that retaining or evicting a sample also retains or evicts its status.
    struct Tangent {
        double value = 0.0;
        bool unknown = false;

        void add(double weight, Tangent input) {
            if (weight == 0.0) return;
            value += weight * input.value;
            unknown = unknown || input.unknown;
        }
    };
    struct Entry {
        Tangent tangent;
        std::uint64_t sweep = 0;
    };
    struct Sample {
        double value = 0.0;
        Tangent tangent;
    };
    struct Stats {
        std::deque<Sample> samples;
        Tangent mean;
        Tangent stddev;
        Tangent previousMean;
        Tangent previousStddev;
        bool initialized = false;
    };

    std::uint64_t sweep = 0;
    std::unordered_map<const INode*, Entry> values;
    std::unordered_map<const INode*, Tangent> priorInputs;
    std::unordered_map<const INode*, std::deque<Tangent>> queues;
    std::unordered_map<const INode*, Stats> stats;
    std::unordered_map<const INode*, double> seeds;

    Tangent tangent(const NodePtr& node) const {
        const auto it = values.find(node.get());
        if (it != values.end()) return it->second.tangent;
        const auto seed = seeds.find(node.get());
        return {seed == seeds.end() ? 0.0 : seed->second};
    }

    void put(INode& node, Tangent value) {
        const auto it = seeds.find(&node);
        if (it != seeds.end()) value.value += it->second;
        values[&node] = {value, sweep};
    }

    template<typename Node>
    std::vector<double> localPartials(Node& node, EvalContext& ctx) const {
        Partials partials;
        if (!node.partials(ctx, partials)) return {};
        std::vector<double> result(node.inputs().size(), 0.0);
        for (const auto& entry : partials.entries())
            if (entry.input < result.size()) result[entry.input] += entry.d;
        return result;
    }

    void generic(INode& node, EvalContext& ctx) {
        auto* base = dynamic_cast<NodeBase*>(&node);
        if (!base) return;
        const auto inputs = node.inputs();
        Tangent out;
        Partials partials;
        // ComputeNode/InPlaceComputeNode expose no partials and therefore stop
        // an active direction. ConditionNode's partials names only the branch
        // it selected; differentiable dag::ops supply their closed-form entries.
        const bool differentiable = base->partials(ctx, partials);
        if (differentiable) {
            for (const auto& entry : partials.entries()) {
                if (entry.input >= inputs.size() || entry.d == 0.0) continue;
                out.add(entry.d, tangent(inputs[entry.input]));
            }
        } else {
            for (const auto& input : inputs) {
                const auto dx = tangent(input);
                if (dx.unknown || dx.value != 0.0) {
                    out.unknown = true;
                    break;
                }
            }
        }
        put(node, out);
    }

    void rollingStats(ts::RollingStats& node, EvalContext& ctx) {
        auto& state = stats[&node];
        const ValuePtr sample = node.inputs().front()->eval(ctx);
        const double x = get_value<double>(sample);
        const auto dx = tangent(node.inputs().front());
        state.previousMean = state.mean;
        state.previousStddev = state.stddev;
        if (!state.initialized) {
            const std::size_t oldCount = node.count() > 0 ? node.count() - 1 : 0;
            const std::size_t retained = std::min(oldCount, node.capacity() - 1);
            for (std::size_t i = 0; i < retained; ++i)
                state.samples.push_back({0.0, {}});
            state.initialized = true;
        }
        state.samples.push_back({x, dx});
        if (state.samples.size() > node.capacity()) state.samples.pop_front();
        state.mean = {};
        for (const auto& item : state.samples)
            state.mean.add(1.0, item.tangent);
        const double count = static_cast<double>(state.samples.size());
        if (count > 0.0) state.mean.value /= count;

        state.stddev = {};
        const double sd = node.stddev();
        if (state.samples.size() > 1 && sd > 0.0) {
            for (const auto& item : state.samples)
                state.stddev.add(item.value - node.mean(), item.tangent);
            const double denom = static_cast<double>(state.samples.size() - 1) * sd;
            state.stddev.value /= denom;
        }
        put(node, state.mean);
    }

    void nodeEvaluated(INode& node, EvalContext& ctx) {
        // Inputs are stable across the root pulls. Only completed evaluations
        // get stamped; clean pulls and inactive branches need no traversal.
        const auto prior = values.find(&node);
        if (prior != values.end() && prior->second.sweep == sweep) return;
        const Tangent held = prior == values.end() ? Tangent{} : prior->second.tangent;
        if (dynamic_cast<Input<double>*>(&node)) {
            put(node, {});
            return;
        }
        if (auto* typed = dynamic_cast<ts::EWMANode*>(&node)) {
            const auto local = localPartials(*typed, ctx);
            const double p = local.empty() ? 0.0 : local.front();
            const auto input = typed->inputs().front();
            const auto dx = tangent(input);
            Tangent out;
            out.add(p, dx);
            out.add(1.0 - p, held);
            put(node, out);
            return;
        }
        if (dynamic_cast<ts::EWMATickRateNode*>(&node)) {
            put(node, {});
            return;
        }
        if (auto* typed = dynamic_cast<ts::RollingStats*>(&node)) {
            if (typed->samples() == ts::Samples::Present) {
                // Its input is a std::optional<double>, which carries no
                // tangent: unknown from here on.
                Tangent out;
                out.unknown = true;
                put(node, out);
                return;
            }
            rollingStats(*typed, ctx);
            return;
        }
        if (auto* typed = dynamic_cast<ts::RollingSumNode*>(&node)) {
            const auto input = typed->inputs().front();
            auto& queue = queues[&node];
            if (queue.empty()) {
                for (std::size_t i = 1; i < typed->filled(); ++i)
                    queue.emplace_back();
            }
            queue.push_back(tangent(input));
            if (queue.size() > typed->capacity()) queue.pop_front();
            Tangent out;
            for (const auto& item : queue) out.add(1.0, item);
            put(node, out);
            return;
        }
        if (auto* typed = dynamic_cast<ts::DeltaNode<double>*>(&node)) {
            const auto input = typed->inputs().front();
            const auto dx = tangent(input);
            auto& previous = priorInputs[&node];
            const auto local = localPartials(*typed, ctx);
            Tangent out;
            if (!local.empty() && local.front() != 0.0) {
                out = dx;
                out.add(-1.0, previous);
            }
            previous = dx;
            put(node, out);
            return;
        }
        if (auto* typed = dynamic_cast<ts::DelayNode<double>*>(&node)) {
            const auto input = typed->inputs().front();
            auto& queue = queues[&node];
            if (queue.empty() && typed->isWarm())
                for (std::size_t i = 0; i < typed->capacity() - 1; ++i)
                    queue.emplace_back();
            queue.push_back(tangent(input));
            Tangent out;
            const std::size_t delay = typed->capacity() - 1;
            if (queue.size() > delay) {
                out = queue.front();
                queue.pop_front();
            }
            put(node, out);
            return;
        }
        if (auto* typed = dynamic_cast<ts::RateLimiterNode<double>*>(&node)) {
            const auto input = typed->inputs().front();
            const auto local = localPartials(*typed, ctx);
            if (!local.empty() && local.front() != 0.0)
                put(node, tangent(input));
            else
                put(node, held);
            return;
        }
        if (auto* typed = dynamic_cast<ts::ZScoreNode*>(&node)) {
            const auto input = typed->inputs().front();
            const auto dx = tangent(input);
            const auto& statsState = stats[&typed->stats()];
            const double sd = typed->stats().prevStddev();
            const double mean = typed->stats().prevMean();
            const ValuePtr sample = input->eval(ctx);
            const double x = get_value<double>(sample);
            Tangent out;
            if (!(sd < 1e-12)) {
                out = dx;
                out.add(-1.0, statsState.previousMean);
                out.value /= sd;
                const auto ds = statsState.previousStddev;
                out.value -= (x - mean) * ds.value / (sd * sd);
                if (x != mean && ds.unknown) out.unknown = true;
            }
            put(node, out);
            return;
        }
        if (auto* typed = dynamic_cast<ts::OutlierGateNode*>(&node)) {
            const auto input = typed->inputs().front();
            if (!typed->lastWasOutlier()) {
                put(node, tangent(input));
            } else {
                const auto& stat = stats[&typed->stats()];
                put(node, stat.mean);
            }
            return;
        }
        generic(node, ctx);
    }

    void resetHistory() {
        // A later root can be the first to report a restore. Earlier roots
        // may already have evaluated inputs shared with it in this sweep.
        std::erase_if(values, [this](const auto& item) { return item.second.sweep != sweep; });
        const auto stale = [this](const auto& item) { return !values.contains(item.first); };
        std::erase_if(priorInputs, stale);
        std::erase_if(queues, stale);
        std::erase_if(stats, stale);
    }
};

inline TemporalTangentNodePtr TemporalTangentNode::make(
    std::string name, std::vector<NodePtr> roots, std::vector<Seed> seeds)
{
    if (roots.empty())
        throw std::invalid_argument("aad::TemporalTangentNode: " + name + " has no roots");
    for (const auto& root : roots)
        if (!root)
            throw std::invalid_argument("aad::TemporalTangentNode: " + name + " has a null root");
    if (seeds.empty())
        throw std::invalid_argument("aad::TemporalTangentNode: " + name + " has no seeds");
    for (const auto& seed : seeds)
        if (!seed.node)
            throw std::invalid_argument(
                "aad::TemporalTangentNode: " + name + " has a seed on a null node");
    auto self = std::shared_ptr<TemporalTangentNode>(
        new TemporalTangentNode(std::move(name), std::move(roots), std::move(seeds)));
    wire(self, self->inputs());
    return self;
}

inline TemporalTangentNode::TemporalTangentNode(
    std::string name, std::vector<NodePtr> roots, std::vector<Seed> seeds)
    : NodeBase(InvalidationMode::Eager)
    , name_(std::move(name))
    , roots_(std::move(roots))
    , seeds_(std::move(seeds))
    , tracking_(std::make_unique<TrackingState>())
{
    for (const auto& seed : seeds_) tracking_->seeds[seed.node.get()] += seed.tangent;
}

inline TemporalTangentNode::~TemporalTangentNode() = default;

inline ValuePtr TemporalTangentNode::eval(EvalContext& ctx) {
    if (ctx.forceRecompute)
        throw std::invalid_argument(
            "aad::TemporalTangentNode '" + name_ + "': forceRecompute would consume a sample twice");
    if (!dirty() && !ctx.forceRecompute) return cached_;
    beginEval();
    ++tracking_->sweep;
    restoreSeen_ = false;
    IEvaluationObserver* const previous = ctx.observer;
    ctx.observer = this;
    std::vector<double> result;
    result.reserve(roots_.size());
    try {
        for (const auto& root : roots_) {
            const ValuePtr value = root->eval(ctx);
            if (!value || value->type() != std::type_index(typeid(double)))
                throw std::invalid_argument(
                    "aad::TemporalTangentNode '" + name_ + "': root " + root->name()
                    + " does not hold a double");
            (void)get_value<double>(value);
            const auto tangent = tracking_->tangent(root);
            if (tangent.unknown)
                throw std::domain_error(
                    "aad::TemporalTangentNode '" + name_ + "': derivative crosses a barrier at "
                    + root->name());
            result.push_back(tangent.value);
        }
    } catch (...) {
        ctx.observer = previous;
        throw;
    }
    ctx.observer = previous;
    cached_ = slot_.emit(std::move(result));
    notifyDownstream();
    endEval();
    return cached_;
}

inline std::string TemporalTangentNode::name() const { return name_; }

inline std::vector<NodePtr> TemporalTangentNode::inputs() const { return roots_; }

inline void TemporalTangentNode::nodeEvaluated(INode& node, EvalContext& ctx) {
    tracking_->nodeEvaluated(node, ctx);
}

inline void TemporalTangentNode::stateRestored() {
    if (!restoreSeen_) {
        tracking_->resetHistory();
        restoreSeen_ = true;
    }
}

} // namespace dag::aad
