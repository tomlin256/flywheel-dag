// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_state_store.inl — implementation of all dag_state_store.hpp declarations
// Included at the bottom of dag_state_store.hpp; never include this file directly.

#pragma once

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <deque>
#include <exception>
#include <fstream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <unordered_set>

namespace dag {

inline detail::StatefulNodeRegistry& detail::statefulNodeRegistry() {
    static StatefulNodeRegistry registry;
    return registry;
}

inline void detail::StatefulNodeRegistry::add(const StatefulNodePtr& node) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (nodes_.size() == nodes_.capacity())
        std::erase_if(nodes_, [](const auto& entry) { return entry.expired(); });
    nodes_.push_back(node);
}

inline std::vector<StatefulNodePtr> detail::StatefulNodeRegistry::live() {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::vector<StatefulNodePtr> result;
    std::erase_if(nodes_, [&](const auto& entry) {
        if (auto node = entry.lock()) {
            result.push_back(std::move(node));
            return false;
        }
        return true;
    });
    return result;
}

template<typename T> requires std::derived_from<T, IStatefulNode> && std::derived_from<T, INode>
void wire(const std::shared_ptr<T>& self, const std::vector<NodePtr>& ins) {
    wire(std::static_pointer_cast<INode>(self), ins);
    detail::statefulNodeRegistry().add(self);
}

inline RestoreSources::ListPtr RestoreSources::behind(const NodePtr& node) {
    const auto [it, fresh] = visited_.try_emplace(node.get());
    if (!fresh) return it->second;
    // References into the map survive rehash as the walk visits more nodes.
    auto& result = it->second;
    const auto inputs = node->inputs();
    if (inputs.empty()) {
        if (auto leaf = std::dynamic_pointer_cast<const NodeBase>(node)) {
            if (auto held = leaf->heldValue()) {
                auto list = std::make_shared<List>();
                list->emplace_back(std::move(leaf), std::move(held));
                result = std::move(list);
            }
        }
        return result;
    }

    ListPtr first;
    std::shared_ptr<List> merged;
    std::unordered_set<const NodeBase*> seen;
    for (const auto& input : inputs) {
        auto list = behind(input);
        if (!list) return nullptr;
        if (!first) { first = list; continue; }
        if (first == list) continue;
        if (!merged) {
            merged = std::make_shared<List>(*first);
            for (const auto& entry : *first) seen.insert(entry.first.get());
        }
        for (const auto& entry : *list) {
            if (seen.insert(entry.first.get()).second) merged->push_back(entry);
        }
    }
    result = merged ? ListPtr(std::move(merged)) : std::move(first);
    return result;
}

inline bool RestoreSources::givenSince(const ListPtr& list) {
    if (!list) return true;
    for (const auto& [source, held] : *list) {
        if (source->givenSince(held)) return true;
    }
    return false;
}

inline void finishRestore(const std::vector<StatefulNodePtr>& nodes) {
    RestoreSources sources;
    for (const auto& node : nodes) node->publishRestored();
    for (const auto& node : nodes) node->settleRestored(sources);
}

// =============================================================================
// INodeState::Value — as<T>() explicit specialisations
// =============================================================================

template<> inline double INodeState::Value::as<double>() const {
    return asDouble();
}
template<> inline bool INodeState::Value::as<bool>() const {
    return asBool();
}
template<> inline std::size_t INodeState::Value::as<std::size_t>() const {
    return asSizeT();
}
template<> inline std::vector<double> INodeState::Value::as<std::vector<double>>() const {
    return asVecDouble();
}

// =============================================================================
// detail::MapValue
// =============================================================================

inline detail::MapValue::MapValue(const std::string& place, std::string key)
    : place_(place), key_(std::move(key)) {}

inline detail::MapValue::Value&
detail::MapValue::operator=(double v) {
    data_ = v; return *this;
}
inline detail::MapValue::Value&
detail::MapValue::operator=(bool v) {
    data_ = v; return *this;
}
inline detail::MapValue::Value&
detail::MapValue::operator=(std::size_t v) {
    data_ = v; return *this;
}
inline detail::MapValue::Value&
detail::MapValue::operator=(const std::vector<double>& v) {
    data_ = v; return *this;
}

template<typename T>
inline T detail::MapValue::get(const char* expected) const {
    if (!data_.has_value())
        throw std::runtime_error("INodeState: " + place_ + ": key absent: '" + key_ + "'");
    if (const auto* v = std::any_cast<T>(&data_)) return *v;
    throw std::runtime_error("INodeState: " + place_ + ": key '" + key_
                             + "' holds a value of another type, where " + expected + " is read");
}

inline double detail::MapValue::asDouble() const {
    return get<double>("a number");
}
inline bool detail::MapValue::asBool() const {
    return get<bool>("true or false");
}
inline std::size_t detail::MapValue::asSizeT() const {
    return get<std::size_t>("a whole number from 0");
}
inline std::vector<double> detail::MapValue::asVecDouble() const {
    return get<std::vector<double>>("an array of numbers");
}

// =============================================================================
// detail::MapNodeState
// =============================================================================

inline detail::MapNodeState::MapNodeState(std::string place)
    : place_(std::move(place)) {}

inline bool detail::MapNodeState::contains(std::string_view key) const {
    const auto it = values_.find(std::string(key));
    return it != values_.end() && it->second.hasValue();
}

inline INodeState::Value&
detail::MapNodeState::operator[](std::string_view key) {
    auto skey = std::string(key);
    return values_.try_emplace(skey, place_, skey).first->second;
}

inline const INodeState::Value&
detail::MapNodeState::operator[](std::string_view key) const {
    auto it = values_.find(std::string(key));
    if (it == values_.end() || !it->second.hasValue())
        throw std::runtime_error(
            "INodeState: " + place_ + ": key absent: '" + std::string(key) + "'");
    return it->second;
}

inline INodeState&
detail::MapNodeState::sub(std::string_view key) {
    auto skey = std::string(key);
    auto& ptr = subs_[skey];
    if (!ptr) ptr = std::make_unique<MapNodeState>(place_ + ", sub-bag '" + skey + "'");
    return *ptr;
}

inline const INodeState&
detail::MapNodeState::sub(std::string_view key) const {
    auto it = subs_.find(std::string(key));
    if (it == subs_.end() || !it->second)
        throw std::runtime_error(
            "INodeState: " + place_ + ": sub-bag absent: '" + std::string(key) + "'");
    return *it->second;
}

// =============================================================================
// IStateStore
// =============================================================================

namespace detail {

inline std::string restoreErrorText(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "an exception that is not a std::exception";
    }
}

struct RestoreBackup {
    explicit RestoreBackup(std::string nodeName)
        : name(std::move(nodeName)), state("node '" + name + "'") {}
    std::string name;
    MapNodeState state;
    bool reached = false;
};

inline void putBack(const std::vector<StatefulNodePtr>& nodes,
                    const std::deque<RestoreBackup>& backups) {
    std::exception_ptr failure;
    std::size_t failedIndex = 0;
    for (std::size_t i = 0; i < backups.size(); ++i) {
        if (!backups[i].reached) continue;
        try {
            nodes[i]->restoreState(backups[i].state);
        } catch (...) {
            if (!failure) {
                failure = std::current_exception();
                failedIndex = i;
            }
        }
    }
    if (failure) {
        std::throw_with_nested(std::runtime_error(
            "IStateStore: the restore threw (" + restoreErrorText(std::current_exception())
            + "), and node '" + backups[failedIndex].name + "' threw when put back ("
            + restoreErrorText(failure) + "): the nodes hold part of the snapshot"));
    }
}

} // namespace detail

template<typename RestoreOne>
inline void IStateStore::restoreEach(const std::vector<StatefulNodePtr>& nodes,
                                     const RestoreOne& restoreOne) {
    std::deque<detail::RestoreBackup> backups;
    for (const auto& node : nodes) {
        const auto* n = dynamic_cast<const INode*>(node.get());
        if (!n) throw std::runtime_error("IStateStore::restoreEach: IStatefulNode is not an INode");
        node->saveState(backups.emplace_back(n->name()).state);
    }
    std::vector<StatefulNodePtr> restored;
    restored.reserve(nodes.size());
    try {
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            auto& reached = backups[i].reached;
            reached = true; // restoreOne may change the node before throwing.
            reached = restoreOne(nodes[i]);
            if (reached) restored.push_back(nodes[i]);
        }
    } catch (...) {
        detail::putBack(nodes, backups);
        throw;
    }
    finishRestore(restored);
}

// =============================================================================
// InMemoryStateStore
// =============================================================================

inline void InMemoryStateStore::save(
    const std::vector<std::shared_ptr<IStatefulNode>>& nodes)
{
    store_.clear();
    for (auto& sn : nodes) {
        auto* n = dynamic_cast<const INode*>(sn.get());
        if (!n)
            throw std::runtime_error(
                "InMemoryStateStore::save: IStatefulNode is not an INode");
        const auto name = n->name();
        sn->saveState(store_.try_emplace(name, "node '" + name + "'").first->second);
    }
    hasSaved_ = true;
}

inline bool InMemoryStateStore::restore(
    const std::vector<std::shared_ptr<IStatefulNode>>& nodes)
{
    if (!hasSaved_) return false;
    std::vector<std::string> missing;
    restoreEach(nodes, [&](const auto& sn) {
        auto* n = dynamic_cast<const INode*>(sn.get());
        if (!n)
            throw std::runtime_error(
                "InMemoryStateStore::restore: IStatefulNode is not an INode");
        auto it = store_.find(n->name());
        if (it == store_.end()) {
            missing.push_back(n->name());
            return false;
        }
        sn->restoreState(it->second);
        return true;
    });
    // Reached only when no node refused: a restore that throws starts no node cold.
    if (!missing.empty()) {
        for (const auto& name : missing)
            spdlog::debug("InMemoryStateStore: no saved state for node '{}'", name);
        spdlog::warn("InMemoryStateStore: {} of {} nodes have no saved state — starting cold",
                     missing.size(), nodes.size());
    }
    return true;
}

inline bool InMemoryStateStore::hasSavedState() const { return hasSaved_; }
inline void InMemoryStateStore::reset() { store_.clear(); hasSaved_ = false; }

// =============================================================================
// JsonFileStateStore — private JsonNodeState implementation
// =============================================================================

namespace detail {

inline std::string describeJsonValue(const nlohmann::json& v) {
    if (v.is_string()) return "a string";
    if (v.is_array()) return "an array";
    if (v.is_object()) return "an object";
    return v.dump();
}

inline nlohmann::json encodeDouble(double v) {
    if (std::isfinite(v)) return v;
    if (std::isnan(v)) return "NaN";
    return v < 0 ? "-Infinity" : "Infinity";
}

inline std::optional<double> decodeDouble(const nlohmann::json& v) {
    if (v.is_number()) return v.get<double>();
    if (v.is_string()) {
        const auto& text = v.get_ref<const std::string&>();
        if (text == "NaN") return std::numeric_limits<double>::quiet_NaN();
        if (text == "Infinity") return std::numeric_limits<double>::infinity();
        if (text == "-Infinity") return -std::numeric_limits<double>::infinity();
    }
    return {};
}

// JsonValue holds a JSON key and refers to its owning bag's object and place.
class JsonValue : public INodeState::Value {
public:
    JsonValue(nlohmann::json& obj, const std::string& place, std::string key)
        : obj_(obj), place_(place), key_(std::move(key)) {}

    INodeState::Value& operator=(double v) override {
        obj_[key_] = encodeDouble(v); return *this;
    }
    INodeState::Value& operator=(bool v) override {
        obj_[key_] = v; return *this;
    }
    INodeState::Value& operator=(std::size_t v) override {
        obj_[key_] = v; return *this;
    }
    INodeState::Value& operator=(const std::vector<double>& v) override {
        nlohmann::json::array_t array;
        array.reserve(v.size());
        for (double x : v) array.push_back(encodeDouble(x));
        obj_[key_] = std::move(array);
        return *this;
    }

private:
    double asDouble() const override {
        const auto& v = value();
        if (const auto number = decodeDouble(v)) return *number;
        refuse(v, "a number");
    }
    bool asBool() const override {
        const auto& v = value();
        if (!v.is_boolean()) refuse(v, "true or false");
        return v.get<bool>();
    }
    std::size_t asSizeT() const override {
        const auto& v = value();
        if (v.is_number_unsigned()) {
            const auto u = v.get<nlohmann::json::number_unsigned_t>();
            if (std::in_range<std::size_t>(u)) return static_cast<std::size_t>(u);
        } else if (v.is_number_integer()) {
            const auto i = v.get<nlohmann::json::number_integer_t>();
            if (std::in_range<std::size_t>(i)) return static_cast<std::size_t>(i);
        } else if (v.is_number_float()) {
            const double d = v.get<double>();
            const double limit = std::ldexp(1.0, std::numeric_limits<std::size_t>::digits);
            if (d >= 0.0 && d < limit && d == std::trunc(d))
                return static_cast<std::size_t>(d);
        }
        refuse(v, "a whole number from 0");
    }
    std::vector<double> asVecDouble() const override {
        const auto& v = value();
        if (!v.is_array()) refuse(v, "an array of numbers");
        std::vector<double> result;
        result.reserve(v.size());
        for (const auto& element : v) {
            const auto number = decodeDouble(element);
            if (!number)
                refuse(element, "an array of numbers", " at index " + std::to_string(result.size()));
            result.push_back(*number);
        }
        return result;
    }

    const nlohmann::json& value() const {
        const auto it = obj_.find(key_);
        if (it == obj_.end())
            throw std::runtime_error(
                "INodeState: " + place_ + ": key absent: '" + key_ + "'");
        return *it;
    }

    [[noreturn]] void refuse(const nlohmann::json& v, const char* expected,
                             const std::string& index = {}) const {
        throw std::runtime_error("INodeState: " + place_ + ": key '" + key_
                                 + "' holds " + describeJsonValue(v) + index
                                 + ", where " + expected + " is read");
    }

    nlohmann::json& obj_;
    const std::string& place_;
    std::string key_;
};

// Built with its JSON object and its place in the snapshot; neither copied nor
// moved because the values it owns refer to that place.
class JsonNodeState : public INodeState {
public:
    JsonNodeState(nlohmann::json& obj, std::string place, bool complete = false)
        : obj_(obj), place_(std::move(place)), complete_(complete) {
        if (!obj_.is_object())
            throw std::runtime_error("INodeState: " + place_ + " holds "
                                     + describeJsonValue(obj_) + ", where an object is read");
    }
    ~JsonNodeState() override = default;
    JsonNodeState(const JsonNodeState&) = delete;
    JsonNodeState& operator=(const JsonNodeState&) = delete;
    JsonNodeState(JsonNodeState&&) = delete;
    JsonNodeState& operator=(JsonNodeState&&) = delete;

    bool contains(std::string_view key) const override { return obj_.contains(key); }
    bool holdsEveryKey() const override { return complete_; }

    INodeState::Value& operator[](std::string_view key) override {
        return getOrCreate(std::string(key));
    }
    const INodeState::Value& operator[](std::string_view key) const override {
        return getOrCreate(std::string(key));
    }

    INodeState& sub(std::string_view key) override {
        auto skey = std::string(key);
        if (!obj_.contains(skey)) obj_[skey] = nlohmann::json::object();
        return child(skey);
    }
    const INodeState& sub(std::string_view key) const override {
        auto skey = std::string(key);
        if (!obj_.contains(skey))
            throw std::runtime_error(
                "INodeState: " + place_ + ": sub-bag absent: '" + skey + "'");
        return child(skey);
    }

private:
    JsonNodeState& child(const std::string& key) const {
        auto& ptr = subs_[key];
        if (!ptr)
            ptr = std::make_unique<JsonNodeState>(obj_.at(key), place_ + ", sub-bag '" + key + "'", complete_);
        return *ptr;
    }

    JsonValue& getOrCreate(const std::string& key) const {
        auto it = proxies_.find(key);
        if (it != proxies_.end()) return *it->second;
        proxies_[key] = std::make_unique<JsonValue>(obj_, place_, key);
        return *proxies_[key];
    }

    nlohmann::json& obj_;
    std::string place_;
    bool complete_;
    mutable std::unordered_map<std::string, std::unique_ptr<JsonValue>>     proxies_;
    mutable std::unordered_map<std::string, std::unique_ptr<JsonNodeState>> subs_;
};

} // namespace detail

// =============================================================================
// JsonFileStateStore
// =============================================================================

inline JsonFileStateStore::JsonFileStateStore(std::filesystem::path file)
    : file_(std::move(file)) {}

inline void JsonFileStateStore::save(
    const std::vector<std::shared_ptr<IStatefulNode>>& nodes)
{
    // ── Build JSON envelope ────────────────────────────────────────────────────
    nlohmann::json envelope;
    envelope["version"] = 1;
    envelope["revision"] = 1;

    // UTC timestamp (seconds precision is enough)
    auto now      = std::chrono::system_clock::now();
    auto t        = std::chrono::system_clock::to_time_t(now);
    char timebuf[32] = {};
    std::strftime(timebuf, sizeof(timebuf), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
    envelope["saved_at"] = timebuf;

    nlohmann::json nodesJson = nlohmann::json::object();

    for (auto& sn : nodes) {
        auto* n = dynamic_cast<const INode*>(sn.get());
        if (!n)
            throw std::runtime_error(
                "JsonFileStateStore::save: IStatefulNode is not an INode");
        nlohmann::json nodeObj = nlohmann::json::object();
        const auto name = n->name();
        detail::JsonNodeState state(nodeObj, "node '" + name + "'", true);
        sn->saveState(state);
        nodesJson[name] = std::move(nodeObj);
    }
    envelope["nodes"] = std::move(nodesJson);

    // ── Atomic write (temp → rename) ───────────────────────────────────────────
    // A bare filename has no parent to create, and create_directories("")
    // throws.
    if (file_.has_parent_path())
        std::filesystem::create_directories(file_.parent_path());
    auto tmp = file_;
    tmp += ".tmp";
    {
        std::ofstream out(tmp);
        if (!out)
            throw std::runtime_error(
                "JsonFileStateStore: cannot open '" + tmp.string() + "' for writing");
        out << envelope.dump(2);
        if (!out)
            throw std::runtime_error(
                "JsonFileStateStore: write failed for '" + tmp.string() + "'");
    }
    std::filesystem::rename(tmp, file_);
    spdlog::debug("JsonFileStateStore: saved {} nodes to '{}'", nodes.size(), file_.string());
}

inline bool JsonFileStateStore::restore(
    const std::vector<std::shared_ptr<IStatefulNode>>& nodes)
{
    if (!std::filesystem::exists(file_)) return false;

    // ── Parse ──────────────────────────────────────────────────────────────────
    nlohmann::json envelope;
    {
        std::ifstream in(file_);
        if (!in)
            throw std::runtime_error(
                "JsonFileStateStore: cannot open '" + file_.string() + "' for reading");
        try {
            in >> envelope;
        } catch (const nlohmann::json::exception& e) {
            throw std::runtime_error(
                std::string("JsonFileStateStore: malformed JSON in '")
                + file_.string() + "': " + e.what());
        }
    }

    if (!envelope.contains("version") || !envelope["version"].is_number_integer())
        throw std::runtime_error(
            "JsonFileStateStore: missing or invalid 'version' field in '"
            + file_.string() + "'");

    const auto& version = envelope["version"];
    if (version != 1)
        throw std::runtime_error(
            "JsonFileStateStore: unsupported snapshot version "
            + version.dump() + " in '" + file_.string() + "'");

    const auto revision = envelope.find("revision");
    const bool complete = revision != envelope.end();
    if (complete) {
        // The parser represents a positive integer token as unsigned. Larger
        // than uint64_t or written with a fraction/exponent, it is a float.
        if (!revision->is_number_unsigned() || *revision == 0 ||
            !std::in_range<std::int64_t>(revision->get<nlohmann::json::number_unsigned_t>()))
            throw std::runtime_error(
                "JsonFileStateStore: invalid 'revision' field in '" + file_.string() + "'");
    }

    if (!envelope.contains("nodes") || !envelope["nodes"].is_object())
        throw std::runtime_error(
            "JsonFileStateStore: missing 'nodes' object in '" + file_.string() + "'");

    auto& nodesJson = envelope["nodes"];

    // ── Restore ────────────────────────────────────────────────────────────────
    std::size_t restored = 0;
    std::vector<std::string> missing;
    restoreEach(nodes, [&](const auto& sn) {
        auto* n = dynamic_cast<const INode*>(sn.get());
        if (!n)
            throw std::runtime_error(
                "JsonFileStateStore::restore: IStatefulNode is not an INode");
        const auto name = n->name();
        auto it = nodesJson.find(name);
        if (it == nodesJson.end()) {
            missing.push_back(name);
            return false;
        }
        detail::JsonNodeState state(*it, "node '" + name + "'", complete);
        sn->restoreState(state);
        ++restored;
        return true;
    });

    // Reached only when no node refused: a restore that throws starts no node cold.
    if (!missing.empty()) {
        for (const auto& name : missing)
            spdlog::debug("JsonFileStateStore: no saved state for node '{}'", name);
        spdlog::warn("JsonFileStateStore: {} of {} nodes have no saved state in '{}' — starting cold",
                     missing.size(), nodes.size(), file_.string());
    }

    spdlog::info("JsonFileStateStore: restored {}/{} nodes from '{}'",
                 restored, nodes.size(), file_.string());
    return true;
}

} // namespace dag
