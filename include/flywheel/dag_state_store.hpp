// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_state_store.hpp — Snapshot/restore interfaces for stateful DAG nodes
//
// Three interfaces and two stores that let a restart resume from saved state
// instead of starting cold:
//
//   INodeState         — per-node key/value state bag with typed access.
//                        Nodes never see JSON; they only see this interface.
//   IStatefulNode      — mixin that stateful time-series nodes implement.
//                        Declares saveState / restoreState against INodeState.
//   IStateStore        — abstraction over the serialization medium.
//                        Engine::saveState / restoreState delegate to this.
//   InMemoryStateStore — in-process store for tests; no filesystem, no JSON.
//   JsonFileStateStore — production store; atomic JSON file write/read.
//
// dag_timeseries.hpp includes this header, so this header must not include it.

#include "dag.hpp"

#include <any>
#include <concepts>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dag {

// =============================================================================
// INodeState
//
// Per-node key/value state bag passed to IStatefulNode::saveState and
// restoreState. Backed by the concrete store; nodes never see the backing type.
//
// CONTRACT:  Value& returned by operator[] is owned by this INodeState and
// valid only for the lifetime of this object. Do not store the reference.
// =============================================================================
class INodeState {
public:
    virtual ~INodeState() = default;

    // ── Value proxy ──────────────────────────────────────────────────────────
    // Returned by operator[]. Supports typed assignment (write path) and
    // typed extraction via as<T>() (read path).
    struct Value {
        virtual ~Value() = default;

        virtual Value& operator=(double)                     = 0;
        virtual Value& operator=(bool)                       = 0;
        virtual Value& operator=(std::size_t)                = 0;
        virtual Value& operator=(const std::vector<double>&) = 0;

        /// Read a double, bool, size_t or vector<double> of the saved type.
        /// In JSON these are a number, true or false, a nonnegative whole
        /// number that fits size_t (3.0 is accepted), and an array of numbers.
        /// A double, including an array element, uses the strings "NaN",
        /// "Infinity" and "-Infinity" for nonfinite values. Null is not a
        /// double: older writers lost the distinction between all three.
        /// A missing key or wrong type throws std::runtime_error naming the
        /// node, each enclosing sub-bag and the key.
        template<typename T> T as() const;

    protected:
        virtual double              asDouble()    const = 0;
        virtual bool                asBool()      const = 0;
        virtual std::size_t         asSizeT()     const = 0;
        virtual std::vector<double> asVecDouble() const = 0;
    };

    virtual Value&       operator[](std::string_view key)       = 0;
    virtual const Value& operator[](std::string_view key) const = 0;

    /// True if the bag holds a value for this key. Older bag implementations
    /// answer no so a node uses its documented stand-in for an optional key.
    virtual bool contains(std::string_view /*key*/) const { return false; }

    /// True if this snapshot holds every applicable key written by the engine's
    /// classes at its revision. They reject a missing key in such a bag. An
    /// unversioned bag can predate a key; nodes read it only when present.
    /// This does not promise that a newer application-defined key is present.
    virtual bool holdsEveryKey() const { return false; }

    /// Return a scoped sub-bag for a named child.
    /// Used when a node delegates serialisation to an owned inner node
    /// (e.g. ZScoreNode → sub("stats") → RollingStats).
    /// The sub-bag is owned by this INodeState and valid for its lifetime.
    virtual INodeState&       sub(std::string_view key)       = 0;
    virtual const INodeState& sub(std::string_view key) const = 0;
};

enum class RestoreMark : std::uint8_t { None, Finished, Unfinished };

/// One upstream walk shared by all nodes settling in the same restore.
class RestoreSources {
public:
    using List = std::vector<std::pair<std::shared_ptr<const NodeBase>, ValuePtr>>;
    using ListPtr = std::shared_ptr<const List>;

    /// Null if any leaf cannot identify deliveries, or has one waiting.
    ListPtr behind(const NodePtr& node);
    static bool givenSince(const ListPtr& list);

private:
    std::unordered_map<const INode*, ListPtr> visited_;
};

// =============================================================================
// IStatefulNode — mixin for DAG nodes that accumulate state over time.
// Node names must be unique across the entire DAG and stable across restarts.
// Do not embed timestamps, pointer addresses, or other runtime-variable data.
// =============================================================================
class IStatefulNode {
public:
    virtual ~IStatefulNode() = default;

    /// Write accumulated state into the provided state bag.
    /// All keys written here must round-trip through restoreState without data
    /// loss. At any point in a run the node must accept its own saved state:
    /// a store puts it back this way when another node refuses a snapshot.
    virtual void saveState(INodeState& state) const = 0;

    /// Restore state from the provided state bag.
    /// If a required key is absent, has the wrong type or holds a value the
    /// node's class documents as refused, throw std::runtime_error naming the
    /// node and leave the node as it was.
    /// Legacy bags may lack supplementary output keys (holdsEveryKey()).
    /// Restore the state alone: finishRestore() publishes after all reads
    /// succeed. Until publication or a new sample, save the restored state
    /// together with any supplementary values the snapshot supplied.
    virtual void restoreState(const INodeState& state) = 0;

    virtual void publishRestored() {}
    /// Identity of the published output, if available without pulling an input.
    virtual ValuePtr publishedValue() const { return {}; }
    virtual void settleRestored(RestoreSources& /*sources*/) {}
    /// Forget that a restore reached this node, without discarding its state.
    virtual RestoreMark takeRestoreMark() { return RestoreMark::None; }

    /// Opt-out for stateful nodes that should not be persisted.
    /// Default: persisted. Override to return false for diagnostic / transient
    /// nodes whose accumulated state has no meaning across restarts.
    virtual bool persistState() const { return true; }
};

using StatefulNodePtr = std::shared_ptr<IStatefulNode>;

namespace detail {

class StatefulNodeRegistry {
public:
    void add(const StatefulNodePtr& node);
    std::vector<StatefulNodePtr> live();

private:
    std::mutex mutex_;
    std::vector<std::weak_ptr<IStatefulNode>> nodes_;
};

StatefulNodeRegistry& statefulNodeRegistry();

} // namespace detail

/// Wire a stateful node after shared ownership is established, and register it
/// weakly for Engine::checkOrphans(). Pass the concrete shared_ptr, not NodePtr.
template<typename T> requires std::derived_from<T, IStatefulNode> && std::derived_from<T, INode>
void wire(const std::shared_ptr<T>& self, const std::vector<NodePtr>& ins);

/// Publish every restored value before settling any node. No input is pulled.
void finishRestore(const std::vector<StatefulNodePtr>& nodes);

// =============================================================================
// IStateStore
//
// Abstraction over the mechanism used to persist and restore stateful node
// state. The engine holds a shared_ptr<IStateStore> and calls save/restore
// without knowing anything about serialisation format or storage medium.
// =============================================================================
class IStateStore {
public:
    virtual ~IStateStore() = default;

    /// Persist state for all provided nodes.
    virtual void save(const std::vector<std::shared_ptr<IStatefulNode>>& nodes) = 0;

    /// Restore state into the provided nodes from a previously saved snapshot.
    /// Returns true  if a snapshot was available and applied.
    /// Returns false if no snapshot exists (first run — nodes left cold).
    /// Call finishRestore() once every restoreState() succeeded, passing only
    /// the nodes actually restored. Inside an Engine, it finishes restored
    /// nodes on behalf of stores that do not finish them all.
    /// Throw std::runtime_error on a parse/version error before changing any
    /// node. On a node's refusal, put back the nodes reached and rethrow. A failure during
    /// finishRestore() leaves the snapshot applied but only partly finished.
    /// restoreEach() implements these node-level guarantees.
    virtual bool restore(const std::vector<std::shared_ptr<IStatefulNode>>& nodes) = 0;

protected:
    /// Save all nodes before the first restore (nodes can share nested state).
    /// restoreOne(node) returns true if restored, false if skipped unchanged.
    /// If it throws, restore the saved bags of all restored nodes, including
    /// the one that threw, without publishing or settling. Rethrow the original
    /// exception. If a put-back fails, still try the rest and throw runtime_error
    /// naming the failed node and both errors, with the original exception nested.
    ///
    /// A put-back has the fidelity of the node's own snapshot, not a bitwise
    /// copy of live state. Its complete bag includes supplementary output keys.
    /// A two-phase node keeps its held value and dirty state; its restored state
    /// remains unfinished until published, replaced by a restore, or sampled.
    /// The next Engine restore discards old marks, so it won't finish a node
    /// just because it was put back. Window reconstruction has the same
    /// rounding limits as an ordinary restore.
    /// On success finishRestore() publishes and settles only the restored nodes.
    template<typename RestoreOne>
    static void restoreEach(const std::vector<StatefulNodePtr>& nodes, const RestoreOne& restoreOne);
};

namespace detail {
// ── MapValue —————————————————————————————————————————————————————————────
// Holds a typed value and its key, referring to its owning bag's place.
class MapValue : public INodeState::Value {
public:
    MapValue(const std::string& place, std::string key);
    Value& operator=(double v)                     override;
    Value& operator=(bool v)                       override;
    Value& operator=(std::size_t v)                override;
    Value& operator=(const std::vector<double>& v) override;

    bool hasValue() const { return data_.has_value(); }

private:
    const std::string& place_;
    std::string key_;
    std::any data_;

    template<typename T> T get(const char* expected) const;

    double              asDouble()    const override;
    bool                asBool()      const override;
    std::size_t         asSizeT()     const override;
    std::vector<double> asVecDouble() const override;
};

// ── MapNodeState ──────────────────────────────────────────────────────────
// Built with its place in the snapshot; neither copied nor moved because
// the values it owns refer to that place.
class MapNodeState : public INodeState {
public:
    explicit MapNodeState(std::string place);
    ~MapNodeState() override = default;
    MapNodeState(const MapNodeState&) = delete;
    MapNodeState& operator=(const MapNodeState&) = delete;
    MapNodeState(MapNodeState&&) = delete;
    MapNodeState& operator=(MapNodeState&&) = delete;

    Value&       operator[](std::string_view key)       override;
    const Value& operator[](std::string_view key) const override;
    bool contains(std::string_view key) const override;
    bool holdsEveryKey() const override { return true; }
    INodeState&       sub(std::string_view key)       override;
    const INodeState& sub(std::string_view key) const override;

private:
    std::string place_;
    std::unordered_map<std::string, MapValue>                     values_;
    std::unordered_map<std::string, std::unique_ptr<MapNodeState>> subs_;
};

} // namespace detail

// =============================================================================
// InMemoryStateStore
//
// In-process store for unit tests. Backed by an unordered_map of
// detail::MapNodeState objects (each implementing INodeState with std::any values).
// No filesystem access, no JSON.
//
// Logging (spdlog's default logger): a save and a restore that finds every
// node log nothing. A restore that finds no saved state for some nodes logs
// one `warn` with their count and the total, and each node's name at `debug`.
// A restore that throws logs neither.
// =============================================================================
class InMemoryStateStore : public IStateStore {
public:
    InMemoryStateStore() = default;

    void save(const std::vector<std::shared_ptr<IStatefulNode>>& nodes) override;
    bool restore(const std::vector<std::shared_ptr<IStatefulNode>>& nodes) override;

    /// True if save() has been called since construction or the last reset().
    bool hasSavedState() const;

    /// Reset to empty — allows a test to call restore() before any save().
    void reset();

private:
    std::unordered_map<std::string, detail::MapNodeState> store_;
    bool hasSaved_ = false;
};

// =============================================================================
// JsonFileStateStore
//
// Production store backed by a JSON file. Uses nlohmann::json internally; no
// JSON type appears in a public signature.
//
// save()    — atomic write: creates parent dirs, writes to <file>.tmp, then
//             renames into place.
// restore() — returns false if the file does not exist (cold start).
//             Throws std::runtime_error on malformed JSON or version mismatch.
//             An unreadable file changes no node; a refused node read uses
//             restoreEach() to put back the nodes reached.
//             Files saved here carry revision 1; restore accepts a later revision
//             as 1. A revision must be written as an integer in [1, 2^63).
//             Without it, bags may lack keys introduced after the first format.
//             The version must be the integer 1.
//             A node the snapshot does not hold starts cold and does not abort
//             the restore.
//
// Logging (spdlog's default logger):
//   save()    — one `debug` line with the node count and the file. A save
//               that fails logs nothing: it throws.
//   restore() — one `info` line, `restored M/N nodes from '<file>'`. When the
//               snapshot does not hold some nodes, one `warn` before it with
//               their count, the total and the file, and each node's name at
//               `debug`. A restore that throws logs none of these.
// =============================================================================
class JsonFileStateStore : public IStateStore {
public:
    /// file — path to the snapshot file (e.g. "state/graph_state.json"). A
    /// relative path is taken from the working directory. The parent directory
    /// is created on first save if it does not exist. A bare filename has no
    /// parent directory, so it is written straight into the working directory.
    explicit JsonFileStateStore(std::filesystem::path file);

    void save(const std::vector<std::shared_ptr<IStatefulNode>>& nodes) override;
    bool restore(const std::vector<std::shared_ptr<IStatefulNode>>& nodes) override;

private:
    std::filesystem::path file_;
};

} // namespace dag

#include "dag_state_store.inl"
