// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_aad_temporal.hpp — derivatives through the evolving state of time-series
// nodes
//
// TemporalTangentNode is a distinct, evaluation-time API for derivatives
// through the evolving state of supported double-valued time-series nodes.
// Tracking must begin before the graph's first sample, and this node must pull
// its roots before another evaluation consumes those samples. Inputs must remain
// stable throughout the sweep of all roots. Structured and
// discrete values remain barriers. Sensitivity state is not persisted and is
// reset when restored state is evaluated.
//
// Never include dag_aad_temporal.inl directly — always include this file.

#include "dag.hpp"
#include "dag_aad_tape.hpp"

#include <memory>
#include <string>
#include <vector>

namespace dag::aad {

// ─────────────────────────────────────────────────────────────────────────────
// TemporalTangentNode — directional sensitivities carried through successive
// stateful time-series updates. Tracking must begin before the first sample;
// this node must pull the roots before any other evaluation consumes a sample.
// Inputs must remain stable throughout the sweep of all roots. An opaque
// contribution, even from history, raises domain_error when it reaches a root.
// Restore discards past sensitivities, not inputs already tracked this sweep.
// ─────────────────────────────────────────────────────────────────────────────
class TemporalTangentNode
    : public NodeBase
    , public IEvaluationObserver
    , public std::enable_shared_from_this<TemporalTangentNode>
{
public:
    static std::shared_ptr<TemporalTangentNode> make(
        std::string name, std::vector<NodePtr> roots, std::vector<Seed> seeds);
    ~TemporalTangentNode() override;

    ValuePtr eval(EvalContext& ctx) override;
    std::string name() const override;
    std::vector<NodePtr> inputs() const override;
    NodeKind kind() const override { return NodeKind::Compute; }

    void nodeEvaluated(INode& node, EvalContext& ctx) override;
    void stateRestored() override;

private:
    struct TrackingState;
    TemporalTangentNode(std::string name, std::vector<NodePtr> roots,
                        std::vector<Seed> seeds);

    std::string name_;
    std::vector<NodePtr> roots_;
    std::vector<Seed> seeds_;
    ValueSlot<std::vector<double>> slot_;
    ValuePtr cached_;
    std::unique_ptr<TrackingState> tracking_;
    bool restoreSeen_ = false;
};

using TemporalTangentNodePtr = std::shared_ptr<TemporalTangentNode>;

} // namespace dag::aad

#include "dag_aad_temporal.inl"
