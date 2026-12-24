// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_timeseries.inl — implementation of all dag_timeseries.hpp declarations
// Included at the bottom of dag_timeseries.hpp; never include this file directly.

#pragma once

namespace dag::ts {

namespace detail {

template<typename T>
void appendExact(std::vector<double>& out, T value) {
    static_assert(sizeof(T) <= sizeof(std::uint64_t));
    std::uint64_t bits;
    if constexpr (std::is_same_v<T, bool>) bits = value ? 1 : 0;
    else bits = static_cast<std::make_unsigned_t<T>>(value);
    out.push_back(static_cast<double>(static_cast<std::uint32_t>(bits)));
    out.push_back(static_cast<double>(static_cast<std::uint32_t>(bits >> 32)));
}

template<typename T>
std::vector<T> readExact(const INodeState& s, std::string_view key, const INode& node) {
    const auto limbs = s[key].as<std::vector<double>>();
    auto refuse = [&]() {
        throw std::runtime_error(std::format(
            "node '{}': invalid integral snapshot key '{}'", node.name(), key));
    };
    if (limbs.size() % 2 != 0) refuse();
    std::vector<T> result;
    result.reserve(limbs.size() / 2);
    for (std::size_t i = 0; i < limbs.size(); i += 2) {
        for (std::size_t j = i; j < i + 2; ++j)
            if (!(limbs[j] >= 0 && limbs[j] < 0x1p32 && limbs[j] == std::trunc(limbs[j]))) refuse();
        const auto bits = static_cast<std::uint64_t>(limbs[i])
                        | (static_cast<std::uint64_t>(limbs[i + 1]) << 32);
        if constexpr (std::is_same_v<T, bool>) {
            if (bits > 1) refuse();
            result.push_back(bits != 0);
        } else {
            using U = std::make_unsigned_t<T>;
            if (bits > std::numeric_limits<U>::max()) refuse();
            const U value = static_cast<U>(bits);
            if constexpr (std::is_signed_v<T>) result.push_back(std::bit_cast<T>(value));
            else result.push_back(value);
        }
    }
    return result;
}

template<typename T>
void writeSnapshotNumber(INodeState& s, std::string_view key, T value) {
    if constexpr (std::is_integral_v<T>) {
        std::vector<double> limbs;
        appendExact(limbs, value);
        s[std::string(key) + "Exact"] = limbs;
    } else {
        s[key] = static_cast<double>(value);
    }
}

template<typename T>
T readSnapshotNumber(const INodeState& s, std::string_view key, const INode& node, std::string_view type);

template<typename T>
bool holdsSnapshotValue(double value) {
    return std::trunc(value) == value
        && value >= static_cast<double>(std::numeric_limits<T>::lowest())
        && value <= static_cast<double>(std::numeric_limits<T>::max());
}

template<typename T>
void checkSnapshotValues(const INode& node, std::string_view type, std::span<const double> values) {
    if constexpr (std::is_integral_v<T>) {
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (!holdsSnapshotValue<T>(values[i]))
                throw std::runtime_error(std::format(
                    "{} '{}': the snapshot's 'buf' holds {} at index {}, which the node's type cannot hold",
                    type, node.name(), values[i], i));
        }
    }
}

template<typename T>
T checkedSnapshotValue(const INode& node, std::string_view type, std::string_view key, double value) {
    if constexpr (std::is_integral_v<T>) {
        if (!holdsSnapshotValue<T>(value))
            throw std::runtime_error(std::format(
                "{} '{}': the snapshot's '{}' holds {}, which the node's type cannot hold",
                type, node.name(), key, value));
    }
    return fromSnapshot<T>(value);
}

template<typename T>
T readSnapshotNumber(const INodeState& s, std::string_view key, const INode& node, std::string_view type) {
    if constexpr (std::is_integral_v<T>) {
        const std::string exact = std::string(key) + "Exact";
        if (s.contains(exact)) {
            if (s.contains(key))
                throw std::runtime_error(std::format("node '{}': snapshot holds both '{}' and '{}'", node.name(), key, exact));
            const auto values = readExact<T>(s, exact, node);
            if (values.size() != 1)
                throw std::runtime_error(std::format("node '{}': invalid integral snapshot key '{}'", node.name(), exact));
            return values[0];
        }
        if (!s.contains(key)) {
            try {
                const auto values = readExact<T>(s, exact, node);
                if (values.size() != 1)
                    throw std::runtime_error(std::format("node '{}': invalid integral snapshot key '{}'", node.name(), exact));
                return values[0];
            } catch (const std::runtime_error&) {
                try {
                    return checkedSnapshotValue<T>(node, type, key, s[key].as<double>());
                } catch (const std::runtime_error& e) {
                    throw std::runtime_error(std::format(
                        "node '{}': cannot read '{}' or '{}': {}", node.name(), key, exact, e.what()));
                }
            }
        }
    }
    return checkedSnapshotValue<T>(node, type, key, s[key].as<double>());
}

template<typename T, typename Buffer>
void writeSnapshotBuffer(INodeState& s, const Buffer& buf) {
    std::vector<double> values;
    if constexpr (std::is_integral_v<T>) {
        for (std::size_t i = 0; i < buf.size(); ++i) appendExact<T>(values, buf[i]);
        s["bufExact"] = values;
    } else {
        for (std::size_t i = 0; i < buf.size(); ++i) values.push_back(static_cast<double>(buf[i]));
        s["buf"] = values;
    }
}

template<typename T>
std::vector<T> readSnapshotBuffer(const INodeState& s, const INode& node, std::string_view type) {
    if constexpr (std::is_integral_v<T>) {
        if (s.contains("bufExact")) {
            if (s.contains("buf"))
                throw std::runtime_error(std::format("node '{}': snapshot holds both 'buf' and 'bufExact'", node.name()));
            return readExact<T>(s, "bufExact", node);
        }
        if (!s.contains("buf")) {
            try {
                return readExact<T>(s, "bufExact", node);
            } catch (const std::runtime_error&) {
                try {
                    const auto values = s["buf"].as<std::vector<double>>();
                    checkSnapshotValues<T>(node, type, values);
                    std::vector<T> result;
                    result.reserve(values.size());
                    for (double value : values) result.push_back(fromSnapshot<T>(value));
                    return result;
                } catch (const std::runtime_error& e) {
                    throw std::runtime_error(std::format(
                        "node '{}': cannot read 'buf' or 'bufExact': {}", node.name(), e.what()));
                }
            }
        }
    }
    const auto values = s["buf"].as<std::vector<double>>();
    checkSnapshotValues<T>(node, type, values);
    std::vector<T> result;
    result.reserve(values.size());
    for (double value : values) result.push_back(fromSnapshot<T>(value));
    return result;
}

inline bool readsKey(const INodeState& s, std::string_view key, bool applies = true) {
    return s.contains(key) || (applies && s.holdsEveryKey());
}

inline bool readSampled(const INodeState& s) {
    return !readsKey(s, "sampled") || s["sampled"].as<bool>();
}

inline bool readsValueKey(const INodeState& s, std::string_view key, bool applies,
                          const INode& node, std::string_view type) {
    const bool standIn = s.contains("standIn") && s["standIn"].as<bool>();
    if (standIn && s.contains(key))
        throw std::runtime_error(std::format(
            "{} '{}': the snapshot holds both 'standIn' and '{}'", type, node.name(), key));
    return readsKey(s, key, applies && !standIn);
}

template<typename T>
void writeNumberOrStandIn(INodeState& s, std::string_view key, const ValuePtr& value) {
    if (value) writeSnapshotNumber<T>(s, key, get_value<T>(value));
    else s["standIn"] = true;
}

template<typename T>
ValuePtr readNumberOrStandIn(const INodeState& s, std::string_view key, bool applies,
                             const INode& node, std::string_view type) {
    const std::string exact = std::string(key) + "Exact";
    const auto actualKey = std::is_integral_v<T> && (s.contains(exact) || !s.contains(key))
                         ? std::string_view(exact) : key;
    if (!readsValueKey(s, actualKey, applies, node, type)) return {};
    // Keep presence separate from a plain number: GCC can misdiagnose the
    // value read from an optional here as uninitialized.
    const T value = readSnapshotNumber<T>(s, key, node, type);
    return applies ? make_value(value) : nullptr;
}

} // namespace detail

template<typename T>
T detail::fromSnapshot(double value) {
    if constexpr (std::is_integral_v<T>) {
        if (value == static_cast<double>(std::numeric_limits<T>::max()))
            return std::numeric_limits<T>::max();
    }
    return static_cast<T>(value);
}

// ─────────────────────────────────────────────────────────────────────────────
// NodeImpl<Derived>
// ─────────────────────────────────────────────────────────────────────────────

template<typename Derived>
void NodeImpl<Derived>::notifyDownstream(
    const ValuePtr& newV, EqualityPolicyPtr& eq)
{
    if (!eq->equal(cached_, newV)) {
        cached_ = newV;
        this->NodeBase::notifyDownstream();
    }
    this->endEval();
}

// ─────────────────────────────────────────────────────────────────────────────
// StatefulNodeBase<Derived, Out, In, State>
// ─────────────────────────────────────────────────────────────────────────────

[[gnu::noinline]] inline void detail::RestoreTrackDeleter::operator()(RestoreTrack* track) const noexcept {
    delete track;
}

template<typename Derived, typename Out, typename In, typename State>
StatefulNodeBase<Derived, Out, In, State>::StatefulNodeBase(
    std::string name, NodePtr upstream, EqualityPolicyPtr eq)
    : upstream_(std::move(upstream))
    , eq_(eq ? std::move(eq) : std::make_shared<TypedEqualityPolicy<Out>>())
    , name_(std::move(name))
{}

template<typename Derived, typename Out, typename In, typename State>
std::string StatefulNodeBase<Derived, Out, In, State>::name() const { return name_; }

template<typename Derived, typename Out, typename In, typename State>
std::vector<NodePtr> StatefulNodeBase<Derived, Out, In, State>::inputs() const {
    return { upstream_ };
}

template<typename Derived, typename Out, typename In, typename State>
ValuePtr StatefulNodeBase<Derived, Out, In, State>::eval(EvalContext& ctx) {
    static_assert(std::is_invocable_r_v<Out,
        decltype(&Derived::doCompute), Derived*, const In&, State&>,
        "Derived must implement Out doCompute(const In&, State&)");
    if (!this->dirty() && !ctx.forceRecompute) return this->cached_;
    if (restore_) [[unlikely]] return evalRestored(ctx);
    this->beginEval();
    // Hold the pulled value while doCompute() reads it, as the ops do: inp
    // refers into it. A reference bound straight to get_value() of the temporary
    // would stay valid only through the producer's own cached_.
    const ValuePtr uv = upstream_->eval(ctx);
    const In* inp = nullptr;
    if constexpr (requires(Derived& node) { node.doSample(uv); }) {
        inp = static_cast<Derived*>(this)->doSample(uv);
        if (inp == nullptr) {
            // No sample: the state and the value stay. A node that has no value
            // yet publishes Out{}, because whoever pulled must be handed one.
            if (this->cached_) this->endEval();
            else this->notifyDownstream(slot_.emit(Out{}), eq_);
            return this->cached_;
        }
    } else {
        inp = &get_value<In>(uv);
    }
    Out result = static_cast<Derived*>(this)->doCompute(*inp, state_);
    // notifyDownstream() owns cached_: it rebinds it only when the policy says
    // the value changed. Rebinding it here as well would give cached_ a new
    // identity on every evaluation, so Engine::cycle, which detects change by
    // pointer identity, would fire this node's output callback on every dirty
    // cycle, and the policy would compare against the previous evaluation
    // instead of the last published value.
    this->notifyDownstream(slot_.emit(std::move(result)), eq_);
    this->evaluationFinished(ctx);
    return this->cached_;
}

template<typename Derived, typename Out, typename In, typename State>
void StatefulNodeBase<Derived, Out, In, State>::saveState(INodeState& s) const {
    static_assert(std::is_invocable_r_v<void,
        decltype(&Derived::doSaveState), const Derived*, INodeState&, const State&>,
        "Derived must implement void doSaveState(INodeState&, const State&) const");
    static_cast<const Derived*>(this)->doSaveState(s, state_);
}

template<typename Derived, typename Out, typename In, typename State>
void StatefulNodeBase<Derived, Out, In, State>::restoreState(const INodeState& s) {
    static_assert(std::is_invocable_r_v<void,
        decltype(&Derived::doRestoreState), Derived*, const INodeState&, State&>,
        "Derived must implement void doRestoreState(const INodeState&, State&)");
    const bool waiting = sampleWaiting();
    const bool fresh = !restore_;
    if (fresh) restore_.reset(new detail::RestoreTrack);
    try {
        static_cast<Derived*>(this)->doRestoreState(s, state_);
    } catch (...) {
        if (fresh) restore_.reset();
        throw;
    }
    // Keep an earlier phase and its sources: a put-back has no second half.
    restore_->waiting = waiting;
    restore_->restored = true;
    restore_->unfinished = true;
}

template<typename Derived, typename Out, typename In, typename State>
bool StatefulNodeBase<Derived, Out, In, State>::sampleWaiting() const {
    using Phase = detail::RestoreTrack::Phase;
    if (restore_ && restore_->phase == Phase::Watching)
        return RestoreSources::givenSince(restore_->sources);
    return this->dirty() && this->cached_ && !(restore_ && restore_->phase == Phase::New);
}

template<typename Derived, typename Out, typename In, typename State>
void StatefulNodeBase<Derived, Out, In, State>::keepRestored(detail::RestoreKept kept, ValuePtr value) {
    if (!restore_) restore_.reset(new detail::RestoreTrack);
    restore_->kept = kept;
    restore_->value = std::move(value);
}

template<typename Derived, typename Out, typename In, typename State>
bool StatefulNodeBase<Derived, Out, In, State>::snapshotSampled() const {
    if (restore_ && restore_->unfinished) return restore_->kept != detail::RestoreKept::NoSample;
    return this->cached_ && !(restore_ && restore_->phase == detail::RestoreTrack::Phase::New);
}

template<typename Derived, typename Out, typename In, typename State>
ValuePtr StatefulNodeBase<Derived, Out, In, State>::snapshotValue() const {
    ValuePtr value = this->cached_;
    if (restore_) {
        if (restore_->kept == detail::RestoreKept::StandIn || restore_->kept == detail::RestoreKept::NoSample)
            return {};
        if (restore_->unfinished) value = restore_->value;
    }
    if constexpr (std::is_floating_point_v<Out>) {
        if (value) {
            const Out x = get_value<Out>(value);
            const double number = static_cast<double>(x);
            if (!std::isnan(number) && detail::fromSnapshot<Out>(number) != x) return {};
        }
    }
    return value;
}

template<typename Derived, typename Out, typename In, typename State>
ValuePtr StatefulNodeBase<Derived, Out, In, State>::restoredValue() {
    if (restore_->kept == detail::RestoreKept::Value) return restore_->value;
    if (restore_->kept == detail::RestoreKept::NoSample) return {};
    if constexpr (requires(const Derived& node, const State& state) { node.doRestoredValue(state); }) {
        auto value = static_cast<const Derived*>(this)->doRestoredValue(state_);
        if (value) return make_value<Out>(std::move(*value));
    }
    return {};
}

template<typename Derived, typename Out, typename In, typename State>
void StatefulNodeBase<Derived, Out, In, State>::publishRestored() {
    if (!restore_ || !restore_->unfinished) return;
    using Phase = detail::RestoreTrack::Phase;
    // Ask the node and its policy before changing even an earlier watch. Once
    // a consumer is told, the value is published even if that consumer throws.
    auto value = restoredValue();
    bool same = false;
    if constexpr (requires(const Out& a, const Out& b) { a == b; }) {
        same = value && this->cached_ && get_value<Out>(this->cached_) == get_value<Out>(value);
    }
    const bool changed = value && !same && !eq_->equal(this->cached_, value);
    restore_->phase = value ? Phase::Published : Phase::New;
    restore_->unfinished = false;
    restore_->sources.reset();
    restore_->value.reset();
    if (!value) {
        this->invalidate();
    } else if (changed) {
        this->cached_ = std::move(value);
        this->notifyDownstream();
    }
}

template<typename Derived, typename Out, typename In, typename State>
void StatefulNodeBase<Derived, Out, In, State>::settleRestored(RestoreSources& sources) {
    using Phase = detail::RestoreTrack::Phase;
    if (!restoredUnsampled() || !this->dirty() || restore_->waiting) return;
    if (restore_->phase == Phase::Watching &&
        (upstream_->dirty() || RestoreSources::givenSince(restore_->sources))) return;
    if (!upstream_->dirty()) {
        this->markClean();
        restore_->phase = Phase::Published;
        restore_->sources.reset();
    } else if (auto held = sources.behind(upstream_)) {
        restore_->sources = std::move(held);
        restore_->phase = Phase::Watching;
    }
}

template<typename Derived, typename Out, typename In, typename State>
RestoreMark StatefulNodeBase<Derived, Out, In, State>::takeRestoreMark() {
    if (!restore_ || !restore_->restored) return RestoreMark::None;
    restore_->restored = false;
    return restore_->unfinished ? RestoreMark::Unfinished : RestoreMark::Finished;
}

template<typename Derived, typename Out, typename In, typename State>
bool StatefulNodeBase<Derived, Out, In, State>::restoredUnsampled() const noexcept {
    using Phase = detail::RestoreTrack::Phase;
    return restore_ && (restore_->phase == Phase::Published || restore_->phase == Phase::Watching);
}

template<typename Derived, typename Out, typename In, typename State>
void StatefulNodeBase<Derived, Out, In, State>::reduceReads(EvalContext& ctx, ReduceReads& out) {
    if (!restoredUnsampled()) NodeBase::reduceReads(ctx, out);
}

template<typename Derived, typename Out, typename In, typename State>
ValuePtr StatefulNodeBase<Derived, Out, In, State>::evalRestored(EvalContext& ctx) {
    using Phase = detail::RestoreTrack::Phase;
    if (ctx.observer) ctx.observer->stateRestored();
    // Neither a source that cannot answer nor an unsuccessful pull ends the watch.
    if (restore_->phase == Phase::Watching && !ctx.forceRecompute &&
        !RestoreSources::givenSince(restore_->sources)) {
        this->beginEval();
        upstream_->eval(ctx);
        this->endEval();
        restore_->sources.reset();
        restore_->phase = Phase::Published;
        return this->cached_;
    }
    restore_.reset();
    return this->eval(ctx);
}

// ─────────────────────────────────────────────────────────────────────────────
// WindowNode<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
std::shared_ptr<WindowNode<T>> WindowNode<T>::make(
    std::string name, NodePtr upstream, std::size_t capacity)
{
    auto self = std::shared_ptr<WindowNode<T>>(
        new WindowNode<T>(std::move(name), std::move(upstream), capacity));
    wire(self, self->inputs());
    return self;
}

template<typename T>
WindowNode<T>::WindowNode(std::string n, NodePtr up, std::size_t cap)
    : StatefulNodeBase<WindowNode<T>, std::deque<T>, T, WindowNodeState<T>>(
        std::move(n), std::move(up), std::make_shared<AlwaysChangedPolicy>())
    , cap_(cap)
{}

template<typename T>
const std::deque<T>& WindowNode<T>::window() const { return this->state_.buf; }

template<typename T>
bool WindowNode<T>::full() const { return this->state_.buf.size() == cap_; }

template<typename T>
std::deque<T> WindowNode<T>::doCompute(const T& x, State& s) {
    s.buf.push_back(x);
    if (s.buf.size() > cap_) s.buf.pop_front();
    return s.buf;
}

template<typename T>
std::optional<std::deque<T>> WindowNode<T>::doRestoredValue(const State& st) const {
    if (st.buf.empty()) return std::nullopt;
    return st.buf;
}

template<typename T>
void WindowNode<T>::doSaveState(INodeState& s, const State& st) const {
    detail::writeSnapshotBuffer<T>(s, st.buf);
}

template<typename T>
void WindowNode<T>::doRestoreState(const INodeState& s, State& st) {
    const auto vec = detail::readSnapshotBuffer<T>(s, *this, "WindowNode");
    if (vec.size() > cap_)
        throw std::runtime_error(
            "WindowNode '" + this->name() + "': the snapshot holds "
            + std::to_string(vec.size()) + " samples, more than the capacity of "
            + std::to_string(cap_));
    st.buf.clear();
    for (const T v : vec) st.buf.push_back(v);
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingStats
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<RollingStats> RollingStats::make(
    std::string name, NodePtr upstream, std::size_t window,
    EqualityPolicyPtr eq, Samples samples)
{
    // Throw, not assert: the default build type defines NDEBUG. A window of 0
    // holds nothing to take a mean or a spread of, and is refused here, by name,
    // and not left to the ring buffer's error at an evaluation.
    if (window == 0)
        throw std::invalid_argument(
            "RollingStats '" + name + "': window must be at least 1");
    // The buffer holds one more than the window. For SIZE_MAX that size wraps to
    // 0, and the first push would throw the buffer's error: refused here, by
    // name, as 0 is. A smaller window too large to hold is refused by the
    // buffer's allocation, in the constructor.
    if (window == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument(
            "RollingStats '" + name + "': window must be less than SIZE_MAX");
    auto self = std::shared_ptr<RollingStats>(
        new RollingStats(std::move(name), std::move(upstream), window, std::move(eq), samples));
    wire(self, self->inputs());
    return self;
}

inline RollingStats::RollingStats(std::string n, NodePtr up, std::size_t w,
                                   EqualityPolicyPtr eq, Samples samples)
    : StatefulNodeBase<RollingStats, double, double, RollingStatsState>(
        std::move(n), std::move(up), std::move(eq))
    , window_(w)
    , samples_(samples)
{
    // One spare slot above the window, so no push can ever hit a full buffer, and
    // one suffix for each slot of the window. Storage is allocated here alone.
    state_.buf.setCapacity(w + 1);
    state_.front.resize(w);
}

inline double RollingStats::mean()     const { return state_.count > 0 ? state_.mean : 0.0; }
inline double RollingStats::variance() const {
    if (state_.count < 2) return 0.0;
    return state_.M2 / static_cast<double>(state_.count - 1);
}
inline double RollingStats::stddev()   const { return std::sqrt(variance()); }
inline std::size_t RollingStats::count() const { return state_.count; }
inline double RollingStats::prevMean()   const { return state_.prevMean; }
inline double RollingStats::prevStddev() const { return state_.prevStddev; }

inline std::optional<double> RollingStats::newestSample() const {
    if (state_.buf.empty()) return std::nullopt;
    return state_.buf.back();
}

inline std::optional<double> RollingStats::doRestoredValue(const State& st) const {
    if (st.buf.empty()) return std::nullopt;
    return st.mean;
}

inline const double* RollingStats::doSample(const ValuePtr& pulled) const {
    if (samples_ == Samples::Every) return &get_value<double>(pulled);
    const std::optional<double>& sample = get_value<std::optional<double>>(pulled);
    return sample.has_value() ? &*sample : nullptr;
}

inline bool RollingStats::partials(EvalContext&, aad::Partials& out) {
    if (samples_ == Samples::Present) return false;
    if (restoredUnsampled()) return true;
    out.add(0, 1.0 / static_cast<double>(state_.count));
    return true;
}

// The mean, had the sample the node last took been another one: the mean it
// holds, moved by 1/count of the sample's move. The update that took the
// sample has already folded it into the mean, and what the mean was before is
// not kept, so the step works from the result, as EWMANode's does, and what
// that step says of its accuracy holds here: the node's mean at the sample the
// node took, and at any other the mean it would hold to within the rounding of
// the numbers on the way. It has no value at any sample while the mean the node
// holds is not finite, which is while a sample that is not finite is in the
// window. The spread (variance(), stddev()) is not a value of the node, and the
// step does not give it.
class RollingStats::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const RollingStats> node) : node_(std::move(node)) {}

    void bind(EvalContext& ctx) override {
        const ValuePtr sample = node_->upstream_->eval(ctx);
        sample_ = get_value<double>(sample);
        held_   = node_->state_.mean;
        count_  = static_cast<double>(node_->state_.count);
    }
    bool binds() const noexcept override { return true; }

    ValuePtr apply(const ReduceInputs& in) override {
        const double x = get_value<double>(in[0]);
        return slot_.emit(held_ + (x - sample_) / count_);
    }

    bool partials(const ReduceInputs&, aad::Partials& out) override {
        out.add(0, 1.0 / count_);
        return true;
    }

private:
    std::shared_ptr<const RollingStats> node_;
    double            sample_ = 0.0;   ///< the sample the node's last update took
    double            held_   = 0.0;   ///< the mean that update left
    double            count_  = 1.0;   ///< the samples in that mean
    ValueSlot<double> slot_;
};

inline std::unique_ptr<IReduceStep> RollingStats::reduceStep() {
    if (samples_ == Samples::Present) return nullptr;
    return std::make_unique<Step>(shared_from_this());
}

inline double RollingStats::doCompute(const double& x, State& s) {
    // Capture stats BEFORE including this sample — used by ZScoreNode for outlier detection
    s.prevMean   = s.count > 0 ? s.mean : 0.0;
    s.prevStddev = (s.count >= 2)
        ? std::sqrt(s.M2 / static_cast<double>(s.count - 1))
        : 0.0;
    push(x, s);
    return s.mean;
}

inline void RollingStats::doSaveState(INodeState& s, const State& st) const {
    std::vector<double> vec;
    vec.reserve(st.buf.size());
    st.buf.for_each_contiguous([&](const double* data, std::size_t n) {
        vec.insert(vec.end(), data, data + n);
    });
    s["buf"]        = vec;
    s["mean"]       = st.mean;
    s["M2"]         = st.M2;
    s["prevMean"]   = st.prevMean;
    s["prevStddev"] = st.prevStddev;
    s["count"]      = st.count;
    s["frontSize"]  = st.frontEnd - st.frontHead;
}

inline void RollingStats::doRestoreState(const INodeState& s, State& st) {
    const auto vec = s["buf"].as<std::vector<double>>();
    if (vec.size() > window_)
        throw std::runtime_error(
            "RollingStats '" + name() + "': the snapshot holds "
            + std::to_string(vec.size()) + " samples, more than the window of "
            + std::to_string(window_));
    const double mean       = s["mean"].as<double>();
    const double M2         = s["M2"].as<double>();
    const double prevMean   = s["prevMean"].as<double>();
    const double prevStddev = s["prevStddev"].as<double>();
    const auto count        = s["count"].as<std::size_t>();
    const auto frontSize    = s.contains("frontSize")
        ? s["frontSize"].as<std::size_t>() : 0;
    if (count != vec.size())
        throw std::runtime_error(std::format(
            "RollingStats '{}': the snapshot's 'count' is {}, where the number of samples in its 'buf' is {}",
            name(), count, vec.size()));
    if (frontSize > vec.size())
        throw std::runtime_error(std::format(
            "RollingStats '{}': the snapshot's 'frontSize' is {}, where the number of samples in its 'buf' is {}",
            name(), frontSize, vec.size()));
    st.buf.clear();
    for (std::size_t i = 0; i < frontSize; ++i) st.buf.push_back(vec[i]);
    flip(st);
    for (std::size_t i = frontSize; i < vec.size(); ++i) {
        st.buf.push_back(vec[i]);
        if (frontSize > 0) pushBack(vec[i], st);
    }
    st.mean       = mean;
    st.M2         = M2;
    st.prevMean   = prevMean;
    st.prevStddev = prevStddev;
    st.count      = count;
    if (frontSize == 0) {
        st.backCount = count;
        st.backMean  = mean;
        st.backM2    = M2;
    }
}

// The window's stats are the front's oldest suffix and the back, combined by
// Chan, Golub and LeVeque's pairwise update. Nothing is subtracted: an eviction
// steps to the next suffix, which never took the evicted sample in.
inline void RollingStats::push(double x, State& s) {
    // window_ is at least 1, because make() refuses 0, so `window_ > 0` always
    // holds. It stays for the optimiser, as in RollingSumNode::doCompute: it shows
    // that pop_front() is never called on an empty buffer.
    if (s.buf.size() == window_ && window_ > 0) {
        if (s.frontHead == s.frontEnd) flip(s);
        s.buf.pop_front();
        ++s.frontHead;
    }
    s.buf.push_back(x);
    pushBack(x, s);

    const std::size_t inFront = s.frontEnd - s.frontHead;
    s.count = inFront + s.backCount;
    if (inFront == 0) {
        s.mean = s.backMean;
        s.M2   = s.backM2;
        return;
    }
    const RollingStatsSuffix& oldest = s.front[s.frontHead];
    const double delta = s.backMean - oldest.mean;
    const double share = static_cast<double>(s.backCount) / static_cast<double>(s.count);
    s.mean = oldest.mean + delta * share;
    s.M2   = oldest.M2 + s.backM2 + delta * delta * static_cast<double>(inFront) * share;
}

inline void RollingStats::pushBack(double x, State& s) {
    ++s.backCount;
    const double delta = x - s.backMean;
    s.backMean += delta / static_cast<double>(s.backCount);
    s.backM2   += delta * (x - s.backMean);
}

// One pass over the window, newest first, so front[j] takes in every sample from
// the j-th oldest to the newest. The pass is one dependency chain through the
// running mean, so each step multiplies by 1/taken, which is off that chain,
// where a division would sit on it.
inline void RollingStats::flip(State& s) {
    // The buffer is at most two contiguous runs, oldest first: walk them backwards.
    std::array<const double*, 2> runs{};
    std::array<std::size_t, 2>   lengths{};
    std::size_t nRuns = 0;
    s.buf.for_each_contiguous([&](const double* data, std::size_t n) {
        runs[nRuns]    = data;
        lengths[nRuns] = n;
        ++nRuns;
    });
    const std::size_t size = s.buf.size();
    double mean = 0.0;
    double M2   = 0.0;
    std::size_t taken = 0;
    for (std::size_t r = nRuns; r-- > 0;) {
        for (std::size_t k = lengths[r]; k-- > 0;) {
            const double x = runs[r][k];
            ++taken;
            const double share = 1.0 / static_cast<double>(taken);
            const double delta = x - mean;
            mean += delta * share;
            M2   += delta * (x - mean);
            s.front[size - taken] = {mean, M2};
        }
    }
    s.frontHead = 0;
    s.frontEnd  = size;
    s.backCount = 0;
    s.backMean  = 0.0;
    s.backM2    = 0.0;
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingSumNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<RollingSumNode> RollingSumNode::make(
    std::string name, NodePtr upstream, std::size_t window,
    EqualityPolicyPtr eq)
{
    // See RollingStats::make — throws rather than asserts, for 0 and for
    // SIZE_MAX, for the same reasons.
    if (window == 0)
        throw std::invalid_argument(
            "RollingSumNode '" + name + "': window must be at least 1");
    if (window == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument(
            "RollingSumNode '" + name + "': window must be less than SIZE_MAX");
    auto self = std::shared_ptr<RollingSumNode>(
        new RollingSumNode(std::move(name), std::move(upstream), window, std::move(eq)));
    wire(self, self->inputs());
    return self;
}

inline RollingSumNode::RollingSumNode(std::string n, NodePtr up, std::size_t w,
                                       EqualityPolicyPtr eq)
    : StatefulNodeBase<RollingSumNode, double, double, RollingSumNodeState>(
        std::move(n), std::move(up), std::move(eq))
    , window_(w)
{
    // One spare slot above the window, so no push can ever hit a full buffer, and
    // a suffix for each slot of the window with a 0 above them. The front starts
    // empty. Storage is allocated here alone.
    state_.buf.setCapacity(w + 1);
    state_.front.assign(w + 1, 0.0);
    state_.frontHead = w;
}

inline bool RollingSumNode::partials(EvalContext&, aad::Partials& out) {
    if (restoredUnsampled()) return true;
    out.add(0, 1.0);
    return true;
}

// The sum, had the sample the node last took been another one: the sum it
// holds, moved by the sample's move. It works from the sum the node holds, as
// EWMANode's step works from the average, and what that step says of its
// accuracy holds here: the node's sum at the sample the node took, and at any
// other the sum it would hold to within the rounding of the numbers on the way.
// It has no value at any sample while the sum the node holds is not finite.
class RollingSumNode::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const RollingSumNode> node) : node_(std::move(node)) {}

    void bind(EvalContext& ctx) override {
        const ValuePtr sample = node_->upstream_->eval(ctx);
        sample_ = get_value<double>(sample);
        held_   = node_->state_.sum;
    }
    bool binds() const noexcept override { return true; }

    ValuePtr apply(const ReduceInputs& in) override {
        const double x = get_value<double>(in[0]);
        return slot_.emit(held_ + (x - sample_));
    }

    bool partials(const ReduceInputs&, aad::Partials& out) override {
        out.add(0, 1.0);
        return true;
    }

private:
    std::shared_ptr<const RollingSumNode> node_;
    double            sample_ = 0.0;   ///< the sample the node's last update took
    double            held_   = 0.0;   ///< the sum that update left
    ValueSlot<double> slot_;
};

inline std::unique_ptr<IReduceStep> RollingSumNode::reduceStep() {
    return std::make_unique<Step>(shared_from_this());
}

// The window's sum is the front's oldest suffix plus the back's sum. Nothing is
// subtracted: an eviction steps to the next suffix, which never took the evicted
// sample in.
inline double RollingSumNode::doCompute(const double& x, State& s) {
    // window_ is at least 1, because make() refuses 0, so `window_ > 0` always
    // holds. It stays for the optimiser: it shows that pop_front() is never called
    // on an empty buffer, and without it the compiler keeps pop_front()'s
    // emptiness check on the path every warm tick takes (a branch and a cold throw
    // block, measured on Apple clang 21).
    if (s.buf.size() == window_ && window_ > 0) {
        s.buf.pop_front();
        // An empty front means the evicted sample was the back's oldest: the
        // samples left are all the back's, and move to the front. Popping first
        // leaves the flip one sample fewer to sum, and keeping the flip out of
        // line keeps its pass off the path every other push takes: inline, it
        // cost each update 0.8 to 2.6 ns more (Apple clang 21, two sessions).
        if (s.frontHead == window_) flip(s);
        else ++s.frontHead;
    }
    s.buf.push_back(x);
    s.backSum += x;
    s.sum = s.front[s.frontHead] + s.backSum;
    return s.sum;
}

// One pass over the buffer, newest first, so front[j] takes in every sample from
// the j-th slot to the newest, which sits at front[window − 1]. The attribute is
// on this definition and not on the declaration: GCC's -Wattributes refuses an
// inline definition that follows a noinline declaration.
[[gnu::noinline]] inline void RollingSumNode::flip(State& s) {
    // The buffer is at most two contiguous runs, oldest first: walk them backwards.
    std::array<const double*, 2> runs{};
    std::array<std::size_t, 2>   lengths{};
    std::size_t nRuns = 0;
    s.buf.for_each_contiguous([&](const double* data, std::size_t n) {
        runs[nRuns]    = data;
        lengths[nRuns] = n;
        ++nRuns;
    });
    std::size_t j = s.front.size() - 1;   // the window: front[window] stays 0
    double suffix = 0.0;
    for (std::size_t r = nRuns; r-- > 0;) {
        for (std::size_t k = lengths[r]; k-- > 0;) {
            suffix += runs[r][k];
            s.front[--j] = suffix;
        }
    }
    s.frontHead = j;
    s.backSum   = 0.0;
}

inline void RollingSumNode::doSaveState(INodeState& s, const State& st) const {
    std::vector<double> vec;
    vec.reserve(st.buf.size());
    st.buf.for_each_contiguous([&](const double* data, std::size_t n) {
        vec.insert(vec.end(), data, data + n);
    });
    s["buf"] = vec;
    s["sum"] = st.sum;
    // The back's count: the samples pushed since the last flip, the buffer's
    // newest. Its key is the one v1.4.0 writes, so a snapshot restores in either.
    s["sinceRecompute"] = st.buf.size() - (window_ - st.frontHead);
}

inline std::optional<double> RollingSumNode::doRestoredValue(const State& st) const {
    if (st.buf.empty()) return std::nullopt;
    return st.sum;
}

inline void RollingSumNode::doRestoreState(const INodeState& s, State& st) {
    const auto vec = s["buf"].as<std::vector<double>>();
    // The front is built in front[window − inFront, window), which a snapshot of
    // more samples than the window would overrun: refused before anything changes.
    if (vec.size() > window_)
        throw std::runtime_error(
            "RollingSumNode '" + name() + "': the snapshot holds "
            + std::to_string(vec.size()) + " samples, more than the window of "
            + std::to_string(window_));
    const double      sum     = s["sum"].as<double>();
    const std::size_t inBack  = std::min(s["sinceRecompute"].as<std::size_t>(), vec.size());
    const std::size_t inFront = vec.size() - inBack;
    // The front from the oldest samples and the back from the newest, as the saved
    // node held them, so a restored node continues the one saved to the bit.
    st.buf.clear();
    for (std::size_t i = 0; i < inFront; ++i) st.buf.push_back(vec[i]);
    flip(st);
    for (std::size_t i = inFront; i < vec.size(); ++i) {
        st.buf.push_back(vec[i]);
        st.backSum += vec[i];
    }
    st.sum = sum;
}

// ─────────────────────────────────────────────────────────────────────────────
// RollingMinMaxNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<RollingMinMaxNode> RollingMinMaxNode::make(
    std::string name, NodePtr upstream, std::size_t window)
{
    // Both buffers hold one more than the window, which wraps to 0 for SIZE_MAX:
    // see RollingStats::make. A window of 0 is accepted.
    if (window == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument(
            "RollingMinMaxNode '" + name + "': window must be less than SIZE_MAX");
    auto self = std::shared_ptr<RollingMinMaxNode>(
        new RollingMinMaxNode(std::move(name), std::move(upstream), window));
    wire(self, self->inputs());
    return self;
}

inline RollingMinMaxNode::RollingMinMaxNode(std::string n, NodePtr up, std::size_t w)
    : StatefulNodeBase<RollingMinMaxNode, std::pair<double,double>, double,
                       RollingMinMaxNodeState>(std::move(n), std::move(up))
    , window_(w)
{
    // A monotonic deque holds at most `window_` entries after eviction plus the
    // one being pushed; the spare slot covers that peak and the window_ == 0 edge.
    state_.minDeq.setCapacity(w + 1);
    state_.maxDeq.setCapacity(w + 1);
}

inline std::pair<double,double> RollingMinMaxNode::doCompute(const double& x, State& s) {
    push(x, s);
    return { s.minDeq.front().val, s.maxDeq.front().val };
}

inline std::optional<std::pair<double, double>> RollingMinMaxNode::doRestoredValue(const State& st) const {
    if (st.minDeq.empty() || st.maxDeq.empty()) return std::nullopt;
    return std::pair{st.minDeq.front().val, st.maxDeq.front().val};
}

inline void RollingMinMaxNode::doSaveState(INodeState& s, const State& st) const {
    // At window zero push() still keeps the newest sample.
    const auto covered = std::min(st.tick, std::max(window_, std::size_t{1}));
    const auto oldest = st.tick - covered;
    std::vector<double> minVals, minTicks, maxVals, maxTicks;
    for (std::size_t i = 0; i < st.minDeq.size(); ++i) {
        minVals.push_back(st.minDeq[i].val);
        minTicks.push_back(static_cast<double>(st.minDeq[i].idx - oldest));
    }
    for (std::size_t i = 0; i < st.maxDeq.size(); ++i) {
        maxVals.push_back(st.maxDeq[i].val);
        maxTicks.push_back(static_cast<double>(st.maxDeq[i].idx - oldest));
    }
    s["minDeq.values"] = minVals;
    s["minDeq.ticks"]  = minTicks;
    s["maxDeq.values"] = maxVals;
    s["maxDeq.ticks"]  = maxTicks;
    s["tick"]          = covered;
}

inline void RollingMinMaxNode::doRestoreState(const INodeState& s, State& st) {
    auto minVals  = s["minDeq.values"].as<std::vector<double>>();
    auto minTicks = s["minDeq.ticks"].as<std::vector<double>>();
    auto maxVals  = s["maxDeq.values"].as<std::vector<double>>();
    auto maxTicks = s["maxDeq.ticks"].as<std::vector<double>>();

    const auto tick = s["tick"].as<std::size_t>();
    const auto checkDeque = [this, tick](std::string_view key, std::span<const double> values,
                                         std::span<const double> ticks) {
        if (values.size() != ticks.size())
            throw std::runtime_error(std::format(
                "RollingMinMaxNode '{}': the snapshot's '{}.values' and '{}.ticks' differ in length, {} and {}",
                name(), key, key, values.size(), ticks.size()));
        const double limit = std::ldexp(1.0, std::numeric_limits<std::size_t>::digits);
        for (std::size_t i = 0; i < ticks.size(); ++i) {
            const double idx = ticks[i];
            if (!(idx >= 0 && idx < limit && idx == std::trunc(idx))
                || static_cast<std::size_t>(idx) >= tick || (i != 0 && idx <= ticks[i - 1]))
                throw std::runtime_error(std::format(
                    "RollingMinMaxNode '{}': the snapshot's '{}.ticks' holds {} at index {}, "
                    "where each is a whole number below its 'tick' of {} and greater than the one before it",
                    name(), key, idx, i, tick));
        }
    };
    checkDeque("minDeq", minVals, minTicks);
    checkDeque("maxDeq", maxVals, maxTicks);
    // push() evicts before appending, so even a zero window holds its newest entry.
    const auto retained = std::max(window_, std::size_t{1});
    const auto covered = std::min(tick, retained);
    const auto oldest = tick - covered;
    const auto restoreDeque = [oldest](RingBuffer<Entry>& deque, const std::vector<double>& values,
                                       const std::vector<double>& ticks) {
        deque.clear();
        for (std::size_t i = 0; i < values.size(); ++i) {
            const auto idx = static_cast<std::size_t>(ticks[i]);
            // Distinct ticks in [oldest, tick) fit even if the saved window was larger.
            if (idx >= oldest) deque.push_back({values[i], idx - oldest});
        }
    };
    restoreDeque(st.minDeq, minVals, minTicks);
    restoreDeque(st.maxDeq, maxVals, maxTicks);
    st.tick = covered;
}

inline void RollingMinMaxNode::push(double x, State& s) {
    // Evict entries outside the window
    while (!s.minDeq.empty() && s.minDeq.front().idx + window_ <= s.tick) s.minDeq.pop_front();
    while (!s.maxDeq.empty() && s.maxDeq.front().idx + window_ <= s.tick) s.maxDeq.pop_front();
    // Maintain monotonic property
    while (!s.minDeq.empty() && s.minDeq.back().val >= x) s.minDeq.pop_back();
    while (!s.maxDeq.empty() && s.maxDeq.back().val <= x) s.maxDeq.pop_back();
    s.minDeq.push_back({x, s.tick});
    s.maxDeq.push_back({x, s.tick});
    ++s.tick;
}

// ─────────────────────────────────────────────────────────────────────────────
// EWMANode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<EWMANode> EWMANode::make(
    std::string name, NodePtr upstream, double alpha,
    EqualityPolicyPtr eq)
{
    // Throw, not assert: the default build type defines NDEBUG, and an
    // out-of-range alpha silently producing a divergent EWMA is exactly the
    // class of failure that must surface rather than be assumed away.
    if (!(alpha > 0.0 && alpha <= 1.0))
        throw std::invalid_argument(
            "EWMANode '" + name + "': alpha must be in (0, 1]");
    auto self = std::shared_ptr<EWMANode>(
        new EWMANode(std::move(name), std::move(upstream), alpha, std::move(eq)));
    wire(self, self->inputs());
    return self;
}

inline EWMANode::EWMANode(std::string n, NodePtr up, double a,
                           EqualityPolicyPtr eq)
    : StatefulNodeBase<EWMANode, double, double, EWMANodeState>(
        std::move(n), std::move(up), std::move(eq))
    , alpha_(a)
{}

inline double EWMANode::doCompute(const double& x, State& s) {
    s.blended = s.initialized;
    s.ewma = s.initialized ? (alpha_ * x + (1.0 - alpha_) * s.ewma) : x;
    s.initialized = true;
    return s.ewma;
}

inline bool EWMANode::partials(EvalContext&, aad::Partials& out) {
    if (restoredUnsampled()) return true;
    out.add(0, state_.blended ? alpha_ : 1.0);
    return true;
}

// The node's last update, applied to another sample, from the state bind()
// read. A blended update is α·x + (1 − α)·previous, and the node keeps its
// result and not the value it started from. So the step moves the result by α
// times the sample's move: held + α·(x − sample). The first update took its
// sample whole, and so does the step.
//
// At the sample the node took the move is exactly 0, and the step gives the
// value the node holds (a negative zero comes back positive). At any other it
// gives what the node would hold to within the rounding of the numbers on the
// way, which are the average held and α times each of the two samples, and not
// to within the rounding of the answer. A sample many orders of magnitude
// larger than the average it was blended into leaves little of that average to
// work from. One that is not finite leaves none, and the step then has no
// value at any sample.
class EWMANode::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const EWMANode> node) : node_(std::move(node)) {}

    void bind(EvalContext& ctx) override {
        const ValuePtr sample = node_->upstream_->eval(ctx);
        sample_  = get_value<double>(sample);
        held_    = node_->state_.ewma;
        blended_ = node_->state_.blended;
    }
    bool binds() const noexcept override { return true; }

    ValuePtr apply(const ReduceInputs& in) override {
        const double x = get_value<double>(in[0]);
        return slot_.emit(blended_ ? held_ + node_->alpha_ * (x - sample_) : x);
    }

    // The node's own partials(), which do not depend on the sample.
    bool partials(const ReduceInputs&, aad::Partials& out) override {
        out.add(0, blended_ ? node_->alpha_ : 1.0);
        return true;
    }

private:
    std::shared_ptr<const EWMANode> node_;
    double            sample_  = 0.0;     ///< the sample the node's last update took
    double            held_    = 0.0;     ///< the average that update left
    bool              blended_ = false;   ///< the update had an average to blend into
    ValueSlot<double> slot_;
};

inline std::unique_ptr<IReduceStep> EWMANode::reduceStep() {
    return std::make_unique<Step>(shared_from_this());
}

inline void EWMANode::doSaveState(INodeState& s, const State& st) const {
    s["ewma"]        = st.ewma;
    s["initialized"] = st.initialized;
}

inline std::optional<double> EWMANode::doRestoredValue(const State& st) const {
    if (!st.initialized) return std::nullopt;
    return st.ewma;
}

inline void EWMANode::doRestoreState(const INodeState& s, State& st) {
    const double ewma = s["ewma"].as<double>();
    const bool initialized = s["initialized"].as<bool>();
    st.ewma = ewma;
    st.initialized = initialized;
}

// ─────────────────────────────────────────────────────────────────────────────
// EWMATickRateNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<EWMATickRateNode> EWMATickRateNode::make(
    std::string name, NodePtr trigger, double alpha,
    EqualityPolicyPtr eq)
{
    // See EWMANode::make — throws rather than asserts for the same reason.
    if (!(alpha > 0.0 && alpha <= 1.0))
        throw std::invalid_argument(
            "EWMATickRateNode '" + name + "': alpha must be in (0, 1]");
    auto self = std::shared_ptr<EWMATickRateNode>(
        new EWMATickRateNode(std::move(name), std::move(trigger), alpha, std::move(eq)));
    wire(self, self->inputs());
    return self;
}

inline EWMATickRateNode::EWMATickRateNode(std::string n, NodePtr trigger, double alpha,
                                           EqualityPolicyPtr eq)
    : StatefulNodeBase<EWMATickRateNode, double, double, EWMATickRateNodeState>(
        std::move(n), std::move(trigger), std::move(eq))
    , alpha_(alpha)
{}

inline double EWMATickRateNode::doCompute(const double& /*trigger*/, State& s) {
    s.rate = alpha_ + (1.0 - alpha_) * s.rate;
    return s.rate;
}

inline bool EWMATickRateNode::partials(EvalContext&, aad::Partials&) { return true; }

// As partials(): no input is read. A reduction then takes the rate as a
// constant, reads nothing above the node, and asks it for no step.
inline void EWMATickRateNode::reduceReads(EvalContext&, ReduceReads&) {}

inline void EWMATickRateNode::doSaveState(INodeState& s, const State& st) const {
    s["rate"] = st.rate;
}

inline void EWMATickRateNode::doRestoreState(const INodeState& s, State& st) {
    st.rate = s["rate"].as<double>();
}

inline std::optional<double> EWMATickRateNode::doRestoredValue(const State& st) const {
    if (!(st.rate > 0.0)) return std::nullopt;
    return st.rate;
}

// ─────────────────────────────────────────────────────────────────────────────
// DeltaNode<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
std::shared_ptr<DeltaNode<T>> DeltaNode<T>::make(std::string name, NodePtr upstream) {
    auto self = std::shared_ptr<DeltaNode<T>>(new DeltaNode<T>(std::move(name), std::move(upstream)));
    wire(self, self->inputs());
    return self;
}

template<typename T>
DeltaNode<T>::DeltaNode(std::string n, NodePtr up)
    : StatefulNodeBase<DeltaNode<T>, T, T, DeltaNodeState<T>>(std::move(n), std::move(up))
{}

template<typename T>
bool DeltaNode<T>::partials(EvalContext&, [[maybe_unused]] aad::Partials& out) {
    if constexpr (std::is_same_v<T, double>) {
        if (this->restoredUnsampled()) return true;
        if (this->state_.differenced) out.add(0, 1.0);
        return true;
    } else {
        return false;
    }
}

template<typename T>
T DeltaNode<T>::doCompute(const T& x, State& s) {
    if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
        if (s.hasPrev && ((s.prev > 0 && x < std::numeric_limits<T>::lowest() + s.prev)
                       || (s.prev < 0 && x > std::numeric_limits<T>::max() + s.prev))) {
            throw std::overflow_error("DeltaNode: difference is outside the output type");
        }
    }
    s.differenced = s.hasPrev;
    T delta  = s.hasPrev ? (x - s.prev) : T{};
    s.prev   = x;
    s.hasPrev = true;
    return delta;
}

template<typename T>
void DeltaNode<T>::doSaveState(INodeState& s, const State& st) const {
    detail::writeSnapshotNumber<T>(s, "prev", st.prev);
    s["hasPrev"] = st.hasPrev;
    if (st.hasPrev) detail::writeNumberOrStandIn<T>(s, "delta", this->snapshotValue());
}

template<typename T>
void DeltaNode<T>::doRestoreState(const INodeState& s, State& st) {
    const T prev = detail::readSnapshotNumber<T>(s, "prev", *this, "DeltaNode");
    const bool hasPrev = s["hasPrev"].as<bool>();
    const ValuePtr value = detail::readNumberOrStandIn<T>(s, "delta", hasPrev, *this, "DeltaNode");
    const auto kept = !hasPrev ? detail::RestoreKept::None
                               : value ? detail::RestoreKept::Value : detail::RestoreKept::StandIn;
    this->keepRestored(kept, value);
    st.prev = prev;
    st.hasPrev = hasPrev;
}

template<typename T>
std::optional<T> DeltaNode<T>::doRestoredValue(const State& st) const {
    if (!st.hasPrev) return std::nullopt;
    return this->cached_ ? get_value<T>(this->cached_) : T{};
}

// ─────────────────────────────────────────────────────────────────────────────
// ThresholdNode<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
std::shared_ptr<ThresholdNode<T>> ThresholdNode<T>::make(
    std::string name, NodePtr upstream,
    T level, Direction dir, T hysteresis)
{
    auto self = std::shared_ptr<ThresholdNode<T>>(
        new ThresholdNode<T>(std::move(name), std::move(upstream), level, dir, hysteresis));
    wire(self, self->inputs());
    return self;
}

template<typename T>
ThresholdNode<T>::ThresholdNode(std::string n, NodePtr up, T l, Direction d, T h)
    : StatefulNodeBase<ThresholdNode<T>, bool, T, ThresholdNodeState<T>>(
        std::move(n), std::move(up), std::make_shared<TypedEqualityPolicy<bool>>())
    , level_(l), hys_(h), dir_(d)
{}

template<typename T>
bool ThresholdNode<T>::doCompute(const T& x, State& s) {
    bool prevState = s.triggered;
    bool newState  = prevState;
    if (dir_ == Direction::Above) {
        if (!prevState && x > level_)            newState = true;
        else if (prevState && x < level_ - hys_) newState = false;
    } else {
        if (!prevState && x < level_)            newState = true;
        else if (prevState && x > level_ + hys_) newState = false;
    }
    s.triggered = newState;
    return newState;
}

template<typename T>
void ThresholdNode<T>::doSaveState(INodeState& s, const State& st) const {
    s["triggered"] = st.triggered;
    s["sampled"] = this->snapshotSampled();
}

template<typename T>
void ThresholdNode<T>::doRestoreState(const INodeState& s, State& st) {
    const bool triggered = s["triggered"].as<bool>();
    this->keepRestored(detail::readSampled(s) ? detail::RestoreKept::None : detail::RestoreKept::NoSample);
    st.triggered = triggered;
}

template<typename T>
std::optional<bool> ThresholdNode<T>::doRestoredValue(const State& st) const { return st.triggered; }

// ─────────────────────────────────────────────────────────────────────────────
// ZScoreNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<ZScoreNode> ZScoreNode::make(
    std::string name, NodePtr upstream,
    RollingStatsPtr stats,
    EqualityPolicyPtr eq)
{
    auto self = std::shared_ptr<ZScoreNode>(
        new ZScoreNode(std::move(name), std::move(upstream), std::move(stats), std::move(eq)));
    wire(self, self->inputs());
    return self;
}

inline std::shared_ptr<ZScoreNode> ZScoreNode::make(
    std::string name, const NodePtr& upstream, std::size_t window,
    EqualityPolicyPtr eq)
{
    // Checked before the RollingStats is built, so the message names this node
    // and not "<name>.stats". See RollingStats::make.
    if (window == 0)
        throw std::invalid_argument(
            "ZScoreNode '" + name + "': window must be at least 1");
    if (window == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument(
            "ZScoreNode '" + name + "': window must be less than SIZE_MAX");
    auto stats = RollingStats::make(name + ".stats", upstream, window);
    auto self = std::shared_ptr<ZScoreNode>(
        new ZScoreNode(std::move(name), upstream, std::move(stats), std::move(eq)));
    wire(self, self->inputs());
    return self;
}

inline ZScoreNode::ZScoreNode(std::string n, NodePtr up,
                               RollingStatsPtr stats,
                               EqualityPolicyPtr eq)
    : StatefulNodeBase<ZScoreNode, double, double, ZScoreNodeState>(
        std::move(n), std::move(up), std::move(eq))
    , stats_(std::move(stats))
{}

inline ValuePtr ZScoreNode::eval(EvalContext& ctx) {
    if (!this->dirty() && !ctx.forceRecompute) return this->cached_;
    if (restorePending()) [[unlikely]] return evalRestored(ctx);
    this->beginEval();
    double x  = get_value<double>(upstream_->eval(ctx));
    stats_->eval(ctx);
    double mu = stats_->prevMean();
    double sd = stats_->prevStddev();
    double z  = score(x, mu, sd);
    // notifyDownstream() owns cached_ — see StatefulNodeBase::eval.
    this->notifyDownstream(slot_.emit(z), eq_);
    this->evaluationFinished(ctx);
    return this->cached_;
}

inline RollingStats& ZScoreNode::stats() { return *stats_; }

// The spread eval() divided by. With none to divide by, z is 0 whatever the
// sample, and names no input.
inline bool ZScoreNode::partials(EvalContext&, aad::Partials& out) {
    if (restoredUnsampled()) return true;
    const double sd = stats_->prevStddev();
    if (!(sd < kFlat)) out.add(0, 1.0 / sd);
    return true;
}

inline double ZScoreNode::score(double x, double mean, double stddev) noexcept {
    return (stddev < kFlat) ? 0.0 : (x - mean) / stddev;
}

// The score of another sample against the mean and the spread the node last
// scored against, which bind() reads from the stats. Both were taken before
// the sample joined the window, so they are what the node's last update
// started from, and the step is that update itself: score(), as eval() calls
// it. So it gives the node's value to the bit at every sample.
class ZScoreNode::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const ZScoreNode> node) : node_(std::move(node)) {}

    void bind(EvalContext&) override {
        mean_   = node_->stats_->prevMean();
        stddev_ = node_->stats_->prevStddev();
    }
    bool binds() const noexcept override { return true; }

    ValuePtr apply(const ReduceInputs& in) override {
        return slot_.emit(score(get_value<double>(in[0]), mean_, stddev_));
    }

    // The node's own partials(), from the spread bind() read.
    bool partials(const ReduceInputs&, aad::Partials& out) override {
        if (!(stddev_ < kFlat)) out.add(0, 1.0 / stddev_);
        return true;
    }

private:
    std::shared_ptr<const ZScoreNode> node_;
    double            mean_   = 0.0;   ///< the mean the node last scored against
    double            stddev_ = 0.0;   ///< and the spread
    ValueSlot<double> slot_;
};

inline std::unique_ptr<IReduceStep> ZScoreNode::reduceStep() {
    return std::make_unique<Step>(shared_from_this());
}

// As partials(): the sample is read only where there is a spread to measure it
// against. Without one the score is 0 whatever the sample, so a reduction takes
// it as a constant and reads nothing above the node.
inline void ZScoreNode::reduceReads(EvalContext&, ReduceReads& out) {
    if (restoredUnsampled()) return;
    if (!(stats_->prevStddev() < kFlat)) out.reads(0);
}

inline void ZScoreNode::doSaveState(INodeState& s, const State&) const {
    stats_->saveState(s.sub("stats"));
}

inline void ZScoreNode::doRestoreState(const INodeState& s, State&) {
    stats_->restoreState(s.sub("stats"));
}

inline std::optional<double> ZScoreNode::doRestoredValue(const State&) const {
    const auto x = stats_->newestSample();
    if (!x) return std::nullopt;
    return score(*x, stats_->prevMean(), stats_->prevStddev());
}

inline void ZScoreNode::publishRestored() {
    stats_->publishRestored();
    StatefulNodeBase::publishRestored();
}

inline void ZScoreNode::settleRestored(RestoreSources& sources) {
    stats_->settleRestored(sources);
    StatefulNodeBase::settleRestored(sources);
}

// ─────────────────────────────────────────────────────────────────────────────
// OutlierGateNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<OutlierGateNode> OutlierGateNode::make(
    std::string name, const NodePtr& upstream, std::size_t window, double zThreshold,
    EqualityPolicyPtr eq)
{
    // Checked before the RollingStats is built: see ZScoreNode::make.
    if (window == 0)
        throw std::invalid_argument(
            "OutlierGateNode '" + name + "': window must be at least 1");
    if (window == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument(
            "OutlierGateNode '" + name + "': window must be less than SIZE_MAX");
    // One shared RollingStats feeds both ZScore and mean access
    auto stats  = RollingStats::make(name + ".stats", upstream, window);
    auto zscore = ZScoreNode::make(name + ".z", upstream, stats);
    auto self   = std::shared_ptr<OutlierGateNode>(
        new OutlierGateNode(std::move(name), upstream, zscore, zThreshold, std::move(eq)));
    wire(self, self->inputs());
    return self;
}

inline OutlierGateNode::OutlierGateNode(std::string n, NodePtr up,
                                         std::shared_ptr<ZScoreNode> z, double thr,
                                         EqualityPolicyPtr eq)
    : StatefulNodeBase<OutlierGateNode, double, double, OutlierGateNodeState>(
        std::move(n), std::move(up), std::move(eq))
    , zNode_(std::move(z))
    , threshold_(thr)
{}

inline ValuePtr OutlierGateNode::eval(EvalContext& ctx) {
    if (!this->dirty() && !ctx.forceRecompute) return this->cached_;
    if (restorePending()) [[unlikely]] return evalRestored(ctx);
    this->beginEval();
    double x  = get_value<double>(upstream_->eval(ctx));
    double z  = get_value<double>(zNode_->eval(ctx));
    double mu = zNode_->stats().mean();
    state_.lastWasOutlier = std::abs(z) >= threshold_;
    double out = state_.lastWasOutlier ? mu : x;
    // notifyDownstream() owns cached_ — see StatefulNodeBase::eval.
    this->notifyDownstream(slot_.emit(out), eq_);
    this->evaluationFinished(ctx);
    return this->cached_;
}

inline bool OutlierGateNode::lastWasOutlier() const { return state_.lastWasOutlier; }

inline bool OutlierGateNode::partials(EvalContext&, aad::Partials& out) {
    if (restoredUnsampled()) return true;
    out.add(0, state_.lastWasOutlier
                   ? 1.0 / static_cast<double>(zNode_->stats().count())
                   : 1.0);
    return true;
}

// The node's last update, applied to another sample. Whether a sample is gated
// is its z-score against the mean and the spread from before it joined the
// window, which is ZScoreNode::score() on what bind() read: the test eval()
// makes, so the step is on the node's side of the threshold at the sample the
// node took, and can be on the other side at another one. A sample that passes
// is the value. A gated one is replaced by the rolling mean, which holds it as
// one sample of `count`: the mean the node holds, moved by 1/count of the
// sample's move, as RollingStats' step gives it.
class OutlierGateNode::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const OutlierGateNode> node) : node_(std::move(node)) {}

    void bind(EvalContext& ctx) override {
        const ValuePtr sample = node_->upstream_->eval(ctx);
        sample_ = get_value<double>(sample);
        const RollingStats* const stats = &node_->zNode_->stats();
        prevMean_   = stats->prevMean();
        prevStddev_ = stats->prevStddev();
        mean_       = stats->mean();
        count_      = static_cast<double>(stats->count());
    }
    bool binds() const noexcept override { return true; }

    ValuePtr apply(const ReduceInputs& in) override {
        const double x = get_value<double>(in[0]);
        return slot_.emit(gated(x) ? mean_ + (x - sample_) / count_ : x);
    }

    // The node's own partials(), on the side of the threshold this sample is.
    bool partials(const ReduceInputs& in, aad::Partials& out) override {
        out.add(0, gated(get_value<double>(in[0])) ? 1.0 / count_ : 1.0);
        return true;
    }

private:
    bool gated(double x) const noexcept {
        return std::abs(ZScoreNode::score(x, prevMean_, prevStddev_)) >= node_->threshold_;
    }

    std::shared_ptr<const OutlierGateNode> node_;
    double            sample_     = 0.0;   ///< the sample the node's last update took
    double            prevMean_   = 0.0;   ///< the mean before that sample joined the window
    double            prevStddev_ = 0.0;   ///< and the spread
    double            mean_       = 0.0;   ///< the mean with it
    double            count_      = 1.0;   ///< the samples in that mean
    ValueSlot<double> slot_;
};

inline std::unique_ptr<IReduceStep> OutlierGateNode::reduceStep() {
    return std::make_unique<Step>(shared_from_this());
}

inline void OutlierGateNode::doSaveState(INodeState& s, const State& st) const {
    s["lastWasOutlier"] = st.lastWasOutlier;
    zNode_->saveState(s.sub("zscore"));
}

inline void OutlierGateNode::doRestoreState(const INodeState& s, State& st) {
    const bool lastWasOutlier = s["lastWasOutlier"].as<bool>();
    zNode_->restoreState(s.sub("zscore"));
    st.lastWasOutlier = lastWasOutlier;
}

inline std::optional<double> OutlierGateNode::doRestoredValue(const State& st) const {
    const auto& stats = zNode_->stats();
    const auto x = stats.newestSample();
    if (!x) return std::nullopt;
    return st.lastWasOutlier ? stats.mean() : *x;
}

// ─────────────────────────────────────────────────────────────────────────────
// RateLimiterNode<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
std::shared_ptr<RateLimiterNode<T>> RateLimiterNode<T>::make(
    std::string name, NodePtr upstream, T minDelta)
{
    auto self = std::shared_ptr<RateLimiterNode<T>>(
        new RateLimiterNode<T>(std::move(name), std::move(upstream), minDelta));
    wire(self, self->inputs());
    return self;
}

template<typename T>
RateLimiterNode<T>::RateLimiterNode(std::string n, NodePtr up, T d)
    : StatefulNodeBase<RateLimiterNode<T>, T, T, RateLimiterNodeState<T>>(std::move(n), std::move(up))
    , minDelta_(d)
{}

template<typename T>
bool RateLimiterNode<T>::partials(EvalContext&, [[maybe_unused]] aad::Partials& out) {
    if constexpr (std::is_same_v<T, double>) {
        if (this->restoredUnsampled()) return true;
        if (this->state_.passed) out.add(0, 1.0);
        return true;
    } else {
        return false;
    }
}

template<typename T>
T RateLimiterNode<T>::doCompute(const T& x, State& s) {
    bool doEmit = !s.hasEmitted;
    if (s.hasEmitted) {
        if constexpr (std::is_same_v<T, bool>) {
            doEmit = (x != s.lastEmitted) >= minDelta_;
        } else if constexpr (std::is_integral_v<T>) {
            using U = std::make_unsigned_t<T>;
            const U distance = x >= s.lastEmitted
                ? static_cast<U>(static_cast<U>(x) - static_cast<U>(s.lastEmitted))
                : static_cast<U>(static_cast<U>(s.lastEmitted) - static_cast<U>(x));
            if constexpr (std::is_signed_v<T>) {
                doEmit = minDelta_ <= 0 || distance >= static_cast<U>(minDelta_);
            } else {
                doEmit = distance >= minDelta_;
            }
        } else {
            doEmit = std::abs(x - s.lastEmitted) >= minDelta_;
        }
    }
    s.passed = doEmit;
    if (doEmit) {
        s.lastEmitted = x;
        s.hasEmitted  = true;
    }
    return s.lastEmitted;
}

template<typename T>
void RateLimiterNode<T>::doSaveState(INodeState& s, const State& st) const {
    detail::writeSnapshotNumber<T>(s, "lastEmitted", st.lastEmitted);
    s["hasEmitted"]  = st.hasEmitted;
}

template<typename T>
void RateLimiterNode<T>::doRestoreState(const INodeState& s, State& st) {
    const T lastEmitted = detail::readSnapshotNumber<T>(s, "lastEmitted", *this, "RateLimiterNode");
    const bool hasEmitted = s["hasEmitted"].as<bool>();
    st.lastEmitted = lastEmitted;
    st.hasEmitted = hasEmitted;
}

template<typename T>
std::optional<T> RateLimiterNode<T>::doRestoredValue(const State& st) const {
    if (!st.hasEmitted) return std::nullopt;
    return st.lastEmitted;
}

// ─────────────────────────────────────────────────────────────────────────────
// DebounceCountNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<DebounceCountNode> DebounceCountNode::make(
    std::string name, NodePtr upstream, std::size_t required)
{
    auto self = std::shared_ptr<DebounceCountNode>(
        new DebounceCountNode(std::move(name), std::move(upstream), required));
    wire(self, self->inputs());
    return self;
}

inline DebounceCountNode::DebounceCountNode(std::string n, NodePtr up, std::size_t req)
    : StatefulNodeBase<DebounceCountNode, bool, bool, DebounceCountNodeState>(
        std::move(n), std::move(up), std::make_shared<TypedEqualityPolicy<bool>>())
    , required_(req)
{}

inline bool DebounceCountNode::doCompute(const bool& in, State& s) {
    s.count = in ? s.count + 1 : 0;
    return (s.count >= required_);
}

inline void DebounceCountNode::doSaveState(INodeState& s, const State& st) const {
    s["count"] = st.count;
    s["sampled"] = snapshotSampled();
}

inline void DebounceCountNode::doRestoreState(const INodeState& s, State& st) {
    const auto count = s["count"].as<std::size_t>();
    keepRestored(detail::readSampled(s) ? detail::RestoreKept::None : detail::RestoreKept::NoSample);
    st.count = count;
}

inline std::optional<bool> DebounceCountNode::doRestoredValue(const State& st) const {
    return st.count >= required_;
}

// ─────────────────────────────────────────────────────────────────────────────
// LatchedDebounceNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<LatchedDebounceNode> LatchedDebounceNode::make(
    std::string name, NodePtr upstream, std::size_t required)
{
    auto self = std::shared_ptr<LatchedDebounceNode>(
        new LatchedDebounceNode(std::move(name), std::move(upstream), required));
    wire(self, self->inputs());
    return self;
}

inline LatchedDebounceNode::LatchedDebounceNode(
    std::string n, NodePtr up, std::size_t req)
    : StatefulNodeBase<LatchedDebounceNode,
                       std::optional<bool>, bool,
                       LatchedDebounceNodeState>(std::move(n), std::move(up))
    , required_(req)
{}

inline std::optional<bool> LatchedDebounceNode::doCompute(const bool& x, State& s) {
    if (x) {
        if (!s.latched && ++s.count >= required_) {
            s.latched = true;
            s.count   = 0;
            return true;
        }
        return std::nullopt;
    } else {
        s.count = 0;
        if (s.latched) {
            s.latched = false;
            return false;
        }
        return std::nullopt;
    }
}

inline void LatchedDebounceNode::doSaveState(INodeState& s, const State& st) const {
    s["latched"] = st.latched;
    s["count"]   = st.count;
    const bool sampled = snapshotSampled();
    s["sampled"] = sampled;
    if (sampled) {
        if (const ValuePtr value = snapshotValue()) s["edge"] = get_value<std::optional<bool>>(value).has_value();
        else s["standIn"] = true;
    }
}

inline void LatchedDebounceNode::doRestoreState(const INodeState& s, State& st) {
    const bool latched = s["latched"].as<bool>();
    const auto count = s["count"].as<std::size_t>();
    const bool sampled = detail::readSampled(s);
    const bool hasEdgeKey = detail::readsValueKey(s, "edge", sampled, *this, "LatchedDebounceNode");
    const bool edge = hasEdgeKey && s["edge"].as<bool>();
    if (!sampled) keepRestored(detail::RestoreKept::NoSample);
    else if (!hasEdgeKey) keepRestored(detail::RestoreKept::StandIn);
    else keepRestored(detail::RestoreKept::Value, make_value(edge ? std::optional{latched} : std::nullopt));
    st.latched = latched;
    st.count = count;
}

inline std::optional<std::optional<bool>> LatchedDebounceNode::doRestoredValue(const State&) const {
    return std::optional<std::optional<bool>>(std::in_place,
        cached_ ? get_value<std::optional<bool>>(cached_) : std::optional<bool>{});
}

// ─────────────────────────────────────────────────────────────────────────────
// DelayNode<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
std::shared_ptr<DelayNode<T>> DelayNode<T>::make(
    std::string name, NodePtr upstream, std::size_t delay,
    T initialValue,
    EqualityPolicyPtr eq)
{
    // The buffer holds one more than the delay, which wraps to 0 for SIZE_MAX:
    // see RollingStats::make. A delay of 0 is accepted.
    if (delay == std::numeric_limits<std::size_t>::max())
        throw std::invalid_argument(
            "DelayNode '" + name + "': delay must be less than SIZE_MAX");
    auto self = std::shared_ptr<DelayNode<T>>(
        new DelayNode<T>(std::move(name), std::move(upstream), delay,
                         std::move(initialValue), std::move(eq)));
    wire(self, self->inputs());
    return self;
}

template<typename T>
DelayNode<T>::DelayNode(std::string n, NodePtr up, std::size_t delay,
                         T initial, EqualityPolicyPtr eq)
    : StatefulNodeBase<DelayNode<T>, T, T, DelayNodeState<T>>(
        std::move(n), std::move(up), std::move(eq))
    , delay_(delay)
    , initial_(std::move(initial))
{
    // doCompute pushes before popping, so the transient peak is delay_ + 1.
    this->state_.buf.setCapacity(delay + 1);
}

template<typename T>
std::size_t DelayNode<T>::bufferedCount() const { return this->state_.buf.size(); }

template<typename T>
bool DelayNode<T>::isWarm() const { return this->state_.warm; }

template<typename T>
bool DelayNode<T>::partials(EvalContext&, [[maybe_unused]] aad::Partials& out) {
    if (this->restoredUnsampled() || delay_ > 0) return true;
    if constexpr (std::is_same_v<T, double>) {
        out.add(0, 1.0);
        return true;
    } else {
        return false;
    }
}

// A delay of 0 passes its sample through, so the step returns the sample's own
// value, as ConditionNode's step returns its branch's, and needs no slot. It
// holds nothing of the node.
template<typename T>
class DelayNode<T>::Step final : public IReduceStep {
public:
    ValuePtr apply(const ReduceInputs& in) override { return in[0]; }

    bool partials(const ReduceInputs&, [[maybe_unused]] aad::Partials& out) override {
        if constexpr (std::is_same_v<T, double>) {
            out.add(0, 1.0);
            return true;
        } else {
            return false;
        }
    }
};

template<typename T>
std::unique_ptr<IReduceStep> DelayNode<T>::reduceStep() {
    if (delay_ > 0) return nullptr;
    return std::make_unique<Step>();
}

// As partials(): only a delay of 0 reads the sample. With a delay of a tick or
// more a reduction takes the delayed value as a constant and reads nothing
// above the node.
template<typename T>
void DelayNode<T>::reduceReads(EvalContext&, ReduceReads& out) {
    if (!this->restoredUnsampled() && delay_ == 0) out.reads(0);
}

template<typename T>
T DelayNode<T>::doCompute(const T& x, State& s) {
    s.buf.push_back(x);
    if (s.buf.size() > delay_) {
        T out = s.buf.front();
        s.buf.pop_front();
        s.warm = true;
        return out;
    }
    return initial_;
}

template<typename T>
void DelayNode<T>::doSaveState(INodeState& s, const State& st) const {
    detail::writeSnapshotBuffer<T>(s, st.buf);
    s["warm"] = st.warm;
    if (st.warm) detail::writeNumberOrStandIn<T>(s, "delayed", this->snapshotValue());
}

template<typename T>
void DelayNode<T>::doRestoreState(const INodeState& s, State& st) {
    const auto vec = detail::readSnapshotBuffer<T>(s, *this, "DelayNode");
    if (vec.size() > delay_)
        throw std::runtime_error(
            "DelayNode '" + this->name() + "': the snapshot holds "
            + std::to_string(vec.size()) + " samples, more than the delay of "
            + std::to_string(delay_));
    const bool warm = s["warm"].as<bool>();
    const ValuePtr value = detail::readNumberOrStandIn<T>(s, "delayed", warm, *this, "DelayNode");
    const bool restoredWarm = warm && vec.size() == delay_;
    const auto kept = !restoredWarm ? detail::RestoreKept::None
                                    : value ? detail::RestoreKept::Value : detail::RestoreKept::StandIn;
    this->keepRestored(kept, value);
    st.buf.clear();
    for (const T v : vec) st.buf.push_back(v);
    st.warm = restoredWarm;
}

template<typename T>
std::optional<T> DelayNode<T>::doRestoredValue(const State& st) const {
    if (st.warm) return this->cached_ ? get_value<T>(this->cached_) : initial_;
    if (st.buf.empty()) return std::nullopt;
    return initial_;
}

// ─────────────────────────────────────────────────────────────────────────────
// makeTimeDelayNode<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
ComputeNodePtr<std::optional<T>, T, std::int64_t>
makeTimeDelayNode(std::string name, NodePtr value, NodePtr timeUs,
                  std::int64_t horizonUs, EqualityPolicyPtr eq) {
    struct Sample { std::int64_t t; T v; };
    auto buf = std::make_shared<std::deque<Sample>>();
    return ComputeNode<std::optional<T>, T, std::int64_t>::make(
        std::move(name),
        std::make_tuple(std::move(value), std::move(timeUs)),
        [buf, horizonUs](const T& v, const std::int64_t& now) -> std::optional<T> {
            // Record a sample only when the value changes: consecutive duplicates
            // across time-only cycles add nothing to an at-or-before query and
            // would grow the ring without bound.
            if (buf->empty() || !(buf->back().v == v))
                buf->push_back(Sample{now, v});
            const std::int64_t asOf = now - horizonUs;
            // Slide the front to the newest sample at or before the query instant;
            // anything older is unreachable by any future (non-decreasing) query.
            while (buf->size() >= 2 && (*buf)[1].t <= asOf) buf->pop_front();
            if (!buf->empty() && buf->front().t <= asOf) return buf->front().v;
            return std::nullopt;   // < horizonUs of history yet (warm-up)
        },
        std::move(eq));
}

// ─────────────────────────────────────────────────────────────────────────────
// IWindowed::windowStatusNode() implementations
//
// Each node stores a weak_ptr to avoid a reference cycle: the companion
// ComputeNode holds *this strongly via inputs_ and the lambda capture, so
// holding the companion strongly here would keep both alive indefinitely.
// Downstream consumers keep the companion alive via their own inputs_ edges.
//
// EVERY ONE OF THESE IS IMPURE, AND MUST STAY InvalidationMode::Eager.
//
// Look at the functor: it IGNORES its declared input — the parameter is
// unnamed — and returns capacity() and filled() read off the captured upstream
// node. The declared input is that node's VALUE; the output is a function of its
// internal STATE. filled() advances while the value sits still, so these nodes
// change on cycles where their declared input does not, and a Lazy version
// would skip exactly then. WindowNode's value counts as changed on every
// evaluation, so a Lazy companion there would not skip; it is Eager because the
// functor reads state it did not declare. Pinned by
// WindowStatusCompanion.* in tests/test_timeseries.cpp: the mode of all five, and
// the behaviour of all but WindowNode.
// ─────────────────────────────────────────────────────────────────────────────

inline NodePtr RollingStats::windowStatusNode() const {
    if (auto existing = windowStatusNode_.lock()) return existing;
    auto self = std::const_pointer_cast<RollingStats>(
        std::static_pointer_cast<const RollingStats>(shared_from_this()));
    auto node = ComputeNode<WindowStatus, double>::make(
        this->name() + ".windowStatus",
        std::make_tuple(std::static_pointer_cast<INode>(self)),
        [self](const double&) -> WindowStatus {
            return { self->capacity(), self->filled() };
        },
        // EAGER, permanently. See the note above windowStatusNode().
        InvalidationMode::Eager);
    windowStatusNode_ = node;
    return node;
}

inline NodePtr RollingSumNode::windowStatusNode() const {
    if (auto existing = windowStatusNode_.lock()) return existing;
    auto self = std::const_pointer_cast<RollingSumNode>(
        std::static_pointer_cast<const RollingSumNode>(shared_from_this()));
    auto node = ComputeNode<WindowStatus, double>::make(
        this->name() + ".windowStatus",
        std::make_tuple(std::static_pointer_cast<INode>(self)),
        [self](const double&) -> WindowStatus {
            return { self->capacity(), self->filled() };
        },
        // EAGER, permanently. See the note above windowStatusNode().
        InvalidationMode::Eager);
    windowStatusNode_ = node;
    return node;
}

inline NodePtr RollingMinMaxNode::windowStatusNode() const {
    if (auto existing = windowStatusNode_.lock()) return existing;
    auto self = std::const_pointer_cast<RollingMinMaxNode>(
        std::static_pointer_cast<const RollingMinMaxNode>(shared_from_this()));
    auto node = ComputeNode<WindowStatus, std::pair<double,double>>::make(
        this->name() + ".windowStatus",
        std::make_tuple(std::static_pointer_cast<INode>(self)),
        [self](const std::pair<double,double>&) -> WindowStatus {
            return { self->capacity(), self->filled() };
        },
        // EAGER, permanently. See the note above windowStatusNode().
        InvalidationMode::Eager);
    windowStatusNode_ = node;
    return node;
}

template<typename T>
NodePtr WindowNode<T>::windowStatusNode() const {
    if (auto existing = windowStatusNode_.lock()) return existing;
    auto self = std::const_pointer_cast<WindowNode<T>>(
        std::static_pointer_cast<const WindowNode<T>>(this->shared_from_this()));
    auto node = ComputeNode<WindowStatus, std::deque<T>>::make(
        this->name() + ".windowStatus",
        std::make_tuple(std::static_pointer_cast<INode>(self)),
        [self](const std::deque<T>&) -> WindowStatus {
            return { self->capacity(), self->filled() };
        },
        // EAGER, permanently. See the note above windowStatusNode().
        InvalidationMode::Eager);
    windowStatusNode_ = node;
    return node;
}

template<typename T>
NodePtr DelayNode<T>::windowStatusNode() const {
    if (auto existing = windowStatusNode_.lock()) return existing;
    auto self = std::const_pointer_cast<DelayNode<T>>(
        std::static_pointer_cast<const DelayNode<T>>(this->shared_from_this()));
    auto node = ComputeNode<WindowStatus, T>::make(
        this->name() + ".windowStatus",
        std::make_tuple(std::static_pointer_cast<INode>(self)),
        [self](const T&) -> WindowStatus {
            return { self->capacity(), self->filled() };
        },
        // EAGER, permanently. See the note above windowStatusNode().
        InvalidationMode::Eager);
    windowStatusNode_ = node;
    return node;
}

} // namespace dag::ts
