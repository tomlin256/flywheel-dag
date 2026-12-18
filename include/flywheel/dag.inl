// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag.inl — template and inline definitions for dag.hpp.
// Included at the bottom of dag.hpp; never include this file directly.

#pragma once

#include <cmath>
#include <typeinfo>

namespace dag {

// ─────────────────────────────────────────────────────────────────────────────
// TypedValue<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
TypedValue<T>::TypedValue(T v) : IValue(typeid(T)), value_(std::move(v)) {}

template<typename T>
const T& TypedValue<T>::get() const { return value_; }

// ─────────────────────────────────────────────────────────────────────────────
// make_value / get_value
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
ValuePtr make_value(T v) { return std::make_shared<TypedValue<T>>(std::move(v)); }

// Hot path: called once per input per node per cycle, so an exact type_index
// compare, not a dynamic_cast. See TypedValue for why they are equivalent.
template<typename T>
const T& get_value(const ValuePtr& v) {
    if (!v) throw std::runtime_error("Null value");
    if (v->type() != std::type_index(typeid(T))) throw std::bad_cast();
    return static_cast<const TypedValue<T>*>(v.get())->get();
}

// ─────────────────────────────────────────────────────────────────────────────
// AlwaysChangedPolicy
// ─────────────────────────────────────────────────────────────────────────────

inline bool AlwaysChangedPolicy::equal(const ValuePtr&, const ValuePtr&) const { return false; }

// ─────────────────────────────────────────────────────────────────────────────
// TypedEqualityPolicy<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
bool TypedEqualityPolicy<T>::equal(const ValuePtr& a, const ValuePtr& b) const {
    if (!a && !b) return true;
    if (!a || !b) return false;
    try { return get_value<T>(a) == get_value<T>(b); }
    catch (...) { return false; }
}

// ─────────────────────────────────────────────────────────────────────────────
// PredicateEqualityPolicy
// ─────────────────────────────────────────────────────────────────────────────

inline PredicateEqualityPolicy::PredicateEqualityPolicy(Pred p) : pred_(std::move(p)) {}

inline bool PredicateEqualityPolicy::equal(const ValuePtr& a, const ValuePtr& b) const {
    return pred_(a, b);
}

// ─────────────────────────────────────────────────────────────────────────────
// EpsilonPolicy<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T, typename E>
EpsilonPolicy<T, E>::EpsilonPolicy(T e) : eps_(e) {}

template<typename T, typename E>
bool EpsilonPolicy<T, E>::equal(const ValuePtr& a, const ValuePtr& b) const {
    if (!a || !b) return false;
    try { return std::abs(get_value<T>(a) - get_value<T>(b)) < eps_; }
    catch (...) { return false; }
}

// ─────────────────────────────────────────────────────────────────────────────
// wire()
// ─────────────────────────────────────────────────────────────────────────────

inline void wire(const NodePtr& self, const std::vector<NodePtr>& ins) {
    for (const auto& in : ins) in->addDownstream(self);
}

// ─────────────────────────────────────────────────────────────────────────────
// The reduction contract
// ─────────────────────────────────────────────────────────────────────────────

inline ReduceInputs::ReduceInputs(std::span<const ValuePtr> values,
                                  std::span<const std::size_t> positions) noexcept
    : values_(values), positions_(positions) {}

inline std::size_t ReduceInputs::size() const noexcept { return positions_.size(); }

inline const ValuePtr& ReduceInputs::operator[](std::size_t i) const noexcept {
    return values_[positions_[i]];
}

inline ReduceReads::ReduceReads(std::span<Use> inputs) noexcept : inputs_(inputs) {}

inline std::size_t ReduceReads::size() const noexcept { return inputs_.size(); }

// A deciding input stays one if the node then names it as read.
inline void ReduceReads::reads(std::size_t input) {
    Use& use = at(input);
    if (use == Use::Unread) use = Use::Read;
}

inline void ReduceReads::decides(std::size_t input) { at(input) = Use::Decides; }

inline ReduceReads::Use& ReduceReads::at(std::size_t input) {
    if (input >= inputs_.size())
        throw std::out_of_range("dag::ReduceReads: input " + std::to_string(input)
            + " of a node that has " + std::to_string(inputs_.size()));
    return inputs_[input];
}

inline bool IReduceStep::partials(const ReduceInputs&, aad::Partials&) { return false; }

inline void IReduceStep::bind(EvalContext&) {}

inline bool IReduceStep::binds() const noexcept { return false; }

// ─────────────────────────────────────────────────────────────────────────────
// NodeBase: the reduction hooks and the derivative hook
// ─────────────────────────────────────────────────────────────────────────────

inline std::unique_ptr<IReduceStep> NodeBase::reduceStep() { return nullptr; }

inline void NodeBase::reduceReads(EvalContext&, ReduceReads& out) {
    for (std::size_t i = 0; i < out.size(); ++i) out.reads(i);
}

inline bool NodeBase::partials(EvalContext&, aad::Partials&) { return false; }

// ─────────────────────────────────────────────────────────────────────────────
// Input<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
std::shared_ptr<Input<T>> Input<T>::make(
    std::string name, T initial,
    EqualityPolicyPtr eq)
{
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<T>>();
    return std::shared_ptr<Input<T>>(
        new Input<T>(std::move(name), std::move(initial), std::move(eq)));
}

template<typename T>
void Input<T>::set(T newVal) {
    auto newV = make_value(std::move(newVal));
    if (!eq_->equal(value_, newV)) {
        value_ = std::move(newV);
        markDirty();
        notifyDownstream();
        if (wakeHook_) wakeHook_();
    }
}

template<typename T>
void Input<T>::restoreFeedback(ValuePtr value, bool pending) {
    value_ = std::move(value);
    markClean();
    if (pending) markDirty();
    notifyDownstream();
}

template<typename T>
const T& Input<T>::get() const { return get_value<T>(value_); }

template<typename T>
void Input<T>::setWakeHook(std::function<void()> hook) { wakeHook_ = std::move(hook); }

template<typename T>
ValuePtr Input<T>::eval(EvalContext& ctx) {
    const bool sampled = dirty();
    markClean();
    if (sampled) evaluationFinished(ctx);
    return value_;
}

template<typename T>
std::string Input<T>::name() const { return name_; }

template<typename T>
std::vector<NodePtr> Input<T>::inputs() const { return {}; }

template<typename T>
Input<T>::Input(std::string n, T initial, EqualityPolicyPtr eq)
    : name_(std::move(n)), value_(make_value(std::move(initial)))
    , eq_(std::move(eq)) {}

// ─────────────────────────────────────────────────────────────────────────────
// ComputeNode<Out, Ins...>
// ─────────────────────────────────────────────────────────────────────────────

template<typename Out, typename... Ins>
ComputeNodePtr<Out, Ins...> ComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn,
    EqualityPolicyPtr eq)
{
    return make(std::move(name), std::move(inNodes), std::move(fn),
                std::move(eq), InvalidationMode::Eager);
}

template<typename Out, typename... Ins>
ComputeNodePtr<Out, Ins...> ComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn, InvalidationMode mode)
{
    return make(std::move(name), std::move(inNodes), std::move(fn), nullptr, mode);
}

template<typename Out, typename... Ins>
ComputeNodePtr<Out, Ins...> ComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn,
    EqualityPolicyPtr eq, InvalidationMode mode)
{
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<Out>>();
    auto self = std::shared_ptr<ComputeNode>(
        new ComputeNode(std::move(name), std::move(inNodes), std::move(fn),
                        std::move(eq), mode));
    wire(self, self->inputs());
    return self;
}

template<typename Out, typename... Ins>
ValuePtr ComputeNode<Out, Ins...>::eval(EvalContext& ctx) {
    if (!dirty() && !ctx.forceRecompute) return cached_;
    countEval<sizeof...(Ins)>();
    beginEval();
    ValuePtr result = applyInputs(ctx, std::index_sequence_for<Ins...>{});
    evaluationFinished(ctx);
    return result;
}

template<typename Out, typename... Ins>
ValuePtr ComputeNode<Out, Ins...>::publish(Out&& result) {
    auto newV = slot_.emit(std::move(result));
    if (!eq_->equal(cached_, newV)) {
        countForcedChange<sizeof...(Ins)>();
        cached_ = newV;
        notifyDownstream();
    }
    endEval();
    return cached_;
}

template<typename Out, typename... Ins>
std::string ComputeNode<Out, Ins...>::name() const { return name_; }

template<typename Out, typename... Ins>
std::vector<NodePtr> ComputeNode<Out, Ins...>::inputs() const {
    return collectInputs(std::index_sequence_for<Ins...>{});
}

template<typename Out, typename... Ins>
ComputeNode<Out, Ins...>::ComputeNode(
    std::string name, InputTuple ins, Fn fn, EqualityPolicyPtr eq,
    InvalidationMode mode)
    : NodeBase(mode), name_(std::move(name)), inputs_(std::move(ins))
    , fn_(std::move(fn)), eq_(std::move(eq)) {}

// Two paths, chosen at compile time: when every input type is trivially
// copyable the values are copied out, and otherwise all are bound by reference.
//
// Copying every input by value would deep-copy a std::vector batch or a
// std::deque window on every cycle, once per consuming node. For a double the
// copy is free, and a shared_ptr's atomic refcount bump is not worth paying to
// avoid it.
//
// Binding references needs the referenced values to stay alive AND stay
// unmodified for the duration of the call. The `held` array does that: it keeps
// each TypedValue alive and pushes its use_count above 1, so no ValueSlot can
// recycle a buffer a reference points into. That matters when ctx.forceRecompute
// is set and two inputs share an upstream node — evaluating the second input
// re-runs the first input's producer, which then emits into a different buffer
// precisely because the first one is still referenced.
//
// WHY THE RESOLVE CHECK LIVES IN HERE AND NOT IN eval(). On the reference-binding
// path the `held` array is what keeps the pulled values alive, so the decision to
// skip has to be made while it is still in scope. Splitting "pull" from "call"
// into two functions would either dangle those references or force an
// Out-shaped return slot on the skip path.
template<typename Out, typename... Ins>
template<std::size_t... Is>
ValuePtr ComputeNode<Out, Ins...>::applyInputs(
    EvalContext& ctx, std::index_sequence<Is...>)
{
    if constexpr ((std::is_trivially_copyable_v<Ins> && ...)) {
        // Cheap to copy, and no atomics. Braced init guarantees left-to-right
        // evaluation, so each value is copied out before the next input runs.
        const std::tuple<Ins...> vals{
            get_value<Ins>(std::get<Is>(inputs_)->eval(ctx))... };
        // Every input has been pulled: still only Maybe means nothing moved.
        if (skipRecompute(ctx)) { endEval(); return cached_; }
        return publish(fn_(std::get<Is>(vals)...));
    } else {
        const ValuePtr held[] = { std::get<Is>(inputs_)->eval(ctx)... };
        if (skipRecompute(ctx)) { endEval(); return cached_; }
        return publish(fn_(get_value<Ins>(held[Is])...));
    }
}

template<typename Out, typename... Ins>
template<std::size_t... Is>
std::vector<NodePtr> ComputeNode<Out, Ins...>::collectInputs(
    std::index_sequence<Is...>) const
{
    return { std::get<Is>(inputs_)... };
}

// The functor, at the values a reduction hands it. The step holds the node,
// whose fn_ it calls, and publishes through a slot of its own, so the node's
// slot_ and cached_ stay as the node's last eval() left them.
template<typename Out, typename... Ins>
class ComputeNode<Out, Ins...>::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const ComputeNode> node) : node_(std::move(node)) {}

    ValuePtr apply(const ReduceInputs& in) override {
        return call(in, std::index_sequence_for<Ins...>{});
    }

private:
    // The references bind into values that the reduction holds for the whole
    // call, so nothing needs copying out.
    template<std::size_t... Is>
    ValuePtr call([[maybe_unused]] const ReduceInputs& in, std::index_sequence<Is...>) {
        return slot_.emit(node_->fn_(get_value<Ins>(in[Is])...));
    }

    std::shared_ptr<const ComputeNode> node_;
    ValueSlot<Out>                     slot_;
};

// Only a Lazy node gives a step. Lazy is its author's statement that the
// functor is a pure function of its inputs, and nothing else says that the
// functor may run at a trial value.
template<typename Out, typename... Ins>
std::unique_ptr<IReduceStep> ComputeNode<Out, Ins...>::reduceStep() {
    if (invalidationMode() != InvalidationMode::Lazy) return nullptr;
    return std::make_unique<Step>(this->shared_from_this());
}

// ─────────────────────────────────────────────────────────────────────────────
// InPlaceComputeNode<Out, Ins...>
// ─────────────────────────────────────────────────────────────────────────────

template<typename Out, typename... Ins>
std::shared_ptr<InPlaceComputeNode<Out, Ins...>> InPlaceComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn,
    EqualityPolicyPtr eq)
{
    return make(std::move(name), std::move(inNodes), std::move(fn),
                std::move(eq), InvalidationMode::Eager);
}

template<typename Out, typename... Ins>
std::shared_ptr<InPlaceComputeNode<Out, Ins...>> InPlaceComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn, InvalidationMode mode)
{
    return make(std::move(name), std::move(inNodes), std::move(fn), nullptr, mode);
}

template<typename Out, typename... Ins>
std::shared_ptr<InPlaceComputeNode<Out, Ins...>> InPlaceComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn,
    EqualityPolicyPtr eq, InvalidationMode mode)
{
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<Out>>();
    auto self = std::shared_ptr<InPlaceComputeNode>(
        new InPlaceComputeNode(std::move(name), std::move(inNodes),
                               std::move(fn), std::move(eq), mode));
    wire(self, self->inputs());
    return self;
}

template<typename Out, typename... Ins>
ValuePtr InPlaceComputeNode<Out, Ins...>::eval(EvalContext& ctx) {
    if (!dirty() && !ctx.forceRecompute) return cached_;
    countEval<sizeof...(Ins)>();
    beginEval();
    ValuePtr result = applyInputs(ctx, std::index_sequence_for<Ins...>{});
    evaluationFinished(ctx);
    return result;
}

// The one line that differs from ComputeNode::publish, and the reason this class
// exists: emit takes a const lvalue, so ValueSlot copy-ASSIGNS scratch_ into the
// recycled TypedValue buffer. std::vector::operator= reuses the destination's
// storage whenever its capacity suffices, so neither the buffer nor scratch_
// gives its allocation back.
template<typename Out, typename... Ins>
ValuePtr InPlaceComputeNode<Out, Ins...>::publish() {
    auto newV = slot_.emit(std::as_const(scratch_));
    if (!eq_->equal(cached_, newV)) {
        countForcedChange<sizeof...(Ins)>();
        cached_ = newV;
        notifyDownstream();
    }
    endEval();
    return cached_;
}

template<typename Out, typename... Ins>
std::string InPlaceComputeNode<Out, Ins...>::name() const { return name_; }

template<typename Out, typename... Ins>
std::vector<NodePtr> InPlaceComputeNode<Out, Ins...>::inputs() const {
    return collectInputs(std::index_sequence_for<Ins...>{});
}

template<typename Out, typename... Ins>
InPlaceComputeNode<Out, Ins...>::InPlaceComputeNode(
    std::string name, InputTuple ins, Fn fn, EqualityPolicyPtr eq,
    InvalidationMode mode)
    : NodeBase(mode), name_(std::move(name)), inputs_(std::move(ins))
    , fn_(std::move(fn)), eq_(std::move(eq)) {}

// The same two paths as ComputeNode::applyInputs, chosen the same way: see the
// note on that definition.
template<typename Out, typename... Ins>
template<std::size_t... Is>
ValuePtr InPlaceComputeNode<Out, Ins...>::applyInputs(
    EvalContext& ctx, std::index_sequence<Is...>)
{
    if constexpr ((std::is_trivially_copyable_v<Ins> && ...)) {
        const std::tuple<Ins...> vals{
            get_value<Ins>(std::get<Is>(inputs_)->eval(ctx))... };
        // A skip leaves scratch_ as the last run left it. The class contract
        // (the functor must overwrite everything it owns) binds the functor when
        // it runs, and it did not run.
        if (skipRecompute(ctx)) { endEval(); return cached_; }
        fn_(scratch_, std::get<Is>(vals)...);
    } else {
        const ValuePtr held[] = { std::get<Is>(inputs_)->eval(ctx)... };
        if (skipRecompute(ctx)) { endEval(); return cached_; }
        fn_(scratch_, get_value<Ins>(held[Is])...);
    }
    return publish();
}

template<typename Out, typename... Ins>
template<std::size_t... Is>
std::vector<NodePtr> InPlaceComputeNode<Out, Ins...>::collectInputs(
    std::index_sequence<Is...>) const
{
    return { std::get<Is>(inputs_)... };
}

// ComputeNode's step, with a scratch of its own for the functor to write into.
// The node's scratch_ holds the value of the node's last run, which the node's
// next run is handed, so a call must not write there. The step's scratch holds
// the value of the step's last call, under the class's contract.
template<typename Out, typename... Ins>
class InPlaceComputeNode<Out, Ins...>::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const InPlaceComputeNode> node) : node_(std::move(node)) {}

    ValuePtr apply(const ReduceInputs& in) override {
        return call(in, std::index_sequence_for<Ins...>{});
    }

private:
    template<std::size_t... Is>
    ValuePtr call([[maybe_unused]] const ReduceInputs& in, std::index_sequence<Is...>) {
        node_->fn_(scratch_, get_value<Ins>(in[Is])...);
        return slot_.emit(std::as_const(scratch_));
    }

    std::shared_ptr<const InPlaceComputeNode> node_;
    Out                                       scratch_{};
    ValueSlot<Out>                            slot_;
};

// Only a Lazy node gives a step: see ComputeNode::reduceStep().
template<typename Out, typename... Ins>
std::unique_ptr<IReduceStep> InPlaceComputeNode<Out, Ins...>::reduceStep() {
    if (invalidationMode() != InvalidationMode::Lazy) return nullptr;
    return std::make_unique<Step>(this->shared_from_this());
}

// ─────────────────────────────────────────────────────────────────────────────
// aad::Partials
// ─────────────────────────────────────────────────────────────────────────────

inline aad::Partials::Partials(Partials&& other) noexcept
    : entries_(std::move(other.entries_)), size_(std::exchange(other.size_, 0)),
      work_(std::move(other.work_)) {}

inline aad::Partials& aad::Partials::operator=(Partials&& other) noexcept {
    if (this != &other) {
        entries_ = std::move(other.entries_);
        size_ = std::exchange(other.size_, 0);
        work_ = std::move(other.work_);
    }
    return *this;
}

[[gnu::noinline, gnu::cold]] inline void aad::Partials::grow(std::size_t input, double d) {
    entries_.push_back({input, d});
    ++size_;
}

inline void aad::Partials::add(std::size_t input, double d) {
    if (size_ == entries_.size()) [[unlikely]] {
        grow(input, d);
        return;
    }
    entries_[size_++] = {input, d};
}

inline std::span<const aad::Partials::Entry> aad::Partials::entries() const noexcept {
    return {entries_.data(), size_};
}

inline void aad::Partials::clear() noexcept { size_ = 0; }

inline aad::Partials::Work& aad::Partials::work() noexcept { return work_; }

// ─────────────────────────────────────────────────────────────────────────────
// TweakableComputeNode<Out, Ins...>
// ─────────────────────────────────────────────────────────────────────────────

template<typename Out, typename... Ins>
std::shared_ptr<TweakableComputeNode<Out, Ins...>> TweakableComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn,
    EqualityPolicyPtr eq)
{
    return make(std::move(name), std::move(inNodes), std::move(fn),
                std::move(eq), InvalidationMode::Eager);
}

template<typename Out, typename... Ins>
std::shared_ptr<TweakableComputeNode<Out, Ins...>> TweakableComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn, InvalidationMode mode)
{
    return make(std::move(name), std::move(inNodes), std::move(fn), nullptr, mode);
}

template<typename Out, typename... Ins>
std::shared_ptr<TweakableComputeNode<Out, Ins...>> TweakableComputeNode<Out, Ins...>::make(
    std::string name, InputTuple inNodes, Fn fn,
    EqualityPolicyPtr eq, InvalidationMode mode)
{
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<Out>>();
    auto self = std::shared_ptr<TweakableComputeNode>(
        new TweakableComputeNode(
            std::move(name), std::move(inNodes), std::move(fn), std::move(eq), mode));
    wire(self, self->inputs());
    return self;
}

template<typename Out, typename... Ins>
ValuePtr TweakableComputeNode<Out, Ins...>::eval(EvalContext& ctx) {
    if (tweaked_) {
        // Return the frozen value without touching the inputs. Marking clean
        // completes the delivery of a new tweak, which tweak() leaves dirty for
        // the engine to collect.
        countEval<sizeof...(Ins)>();
        markClean();
        evaluationFinished(ctx);
        return cached_;
    }
    if (!dirty() && !ctx.forceRecompute) return cached_;

    // Normal computation path.
    countEval<sizeof...(Ins)>();
    beginEval();
    ValuePtr result = applyInputs(ctx, std::index_sequence_for<Ins...>{});
    evaluationFinished(ctx);
    return result;
}

template<typename Out, typename... Ins>
ValuePtr TweakableComputeNode<Out, Ins...>::publish(Out&& result) {
    auto newV = slot_.emit(std::move(result));
    if (!eq_->equal(cached_, newV)) {
        countForcedChange<sizeof...(Ins)>();
        cached_ = newV;
        notifyDownstream();
    }
    endEval();
    return cached_;
}

template<typename Out, typename... Ins>
void TweakableComputeNode<Out, Ins...>::propagate(Dirtiness incoming) {
    if (tweaked_) return;   // ← absorb while frozen, on BOTH entry points
    NodeBase::propagate(incoming);
}

template<typename Out, typename... Ins>
std::string TweakableComputeNode<Out, Ins...>::name() const { return name_; }

template<typename Out, typename... Ins>
std::vector<NodePtr> TweakableComputeNode<Out, Ins...>::inputs() const {
    return collectInputs(std::index_sequence_for<Ins...>{});
}

template<typename Out, typename... Ins>
void TweakableComputeNode<Out, Ins...>::tweak(Out val) {
    auto newV = make_value(std::move(val));
    tweaked_  = true;

    // An equal tweak only freezes. cached_ keeps its identity, because the
    // engine detects change by pointer identity and a new pointer for the same
    // value would read as a change. The state is left alone too. A delivery
    // still pending from an earlier tweak must survive, and an input change
    // pending from before the freeze is harmless: eval() returns the frozen
    // value.
    if (eq_->equal(cached_, newV)) return;

    // A new value is published as an evaluation would publish it, and downstream
    // is notified. The node stays dirty until it is evaluated, which propagate()
    // preserves by absorbing everything while frozen, so the engine evaluates it
    // once more and delivers the tweak to the node's own output. A clean node
    // would never be evaluated again while frozen.
    cached_ = std::move(newV);
    markDirty();
    notifyDownstream();
}

template<typename Out, typename... Ins>
void TweakableComputeNode<Out, Ins...>::clearTweak() {
    if (!tweaked_) return;
    tweaked_ = false;
    // The frozen value no longer applies, but whether the recomputed one
    // differs is not known until the node recomputes. invalidate() expresses
    // exactly that: this node goes Dirty, so it recomputes, even when it is Lazy,
    // and its consumers go Maybe. Its eval() then tells them Dirty only if the
    // value moved, and a Lazy consumer skips when it did not. If a changed tweak
    // is still pending, the node is already Dirty, and the tweak has already told
    // its consumers.
    invalidate();
}

template<typename Out, typename... Ins>
bool TweakableComputeNode<Out, Ins...>::isTweaked() const { return tweaked_; }

template<typename Out, typename... Ins>
std::optional<Out> TweakableComputeNode<Out, Ins...>::tweakValue() const {
    if (!tweaked_) return std::nullopt;
    return get_value<Out>(cached_);
}

// A frozen value depends on no input, so it names none, and a pass stops here
// without reading the inputs the freeze is ignoring. Those inputs can be dirty:
// propagate() absorbs their invalidations while frozen.
template<typename Out, typename... Ins>
bool TweakableComputeNode<Out, Ins...>::partials(EvalContext&, aad::Partials&) {
    return tweaked_;
}

template<typename Out, typename... Ins>
TweakableComputeNode<Out, Ins...>::TweakableComputeNode(
    std::string name, InputTuple ins, Fn fn,
    EqualityPolicyPtr eq, InvalidationMode mode)
    : NodeBase(mode), name_(std::move(name)), inputs_(std::move(ins))
    , fn_(std::move(fn)), eq_(std::move(eq)) {}

// See ComputeNode::applyInputs for why the two paths differ, and why the resolve
// check lives here rather than in eval().
template<typename Out, typename... Ins>
template<std::size_t... Is>
ValuePtr TweakableComputeNode<Out, Ins...>::applyInputs(
    EvalContext& ctx, std::index_sequence<Is...>)
{
    if constexpr ((std::is_trivially_copyable_v<Ins> && ...)) {
        const std::tuple<Ins...> vals{
            get_value<Ins>(std::get<Is>(inputs_)->eval(ctx))... };
        if (skipRecompute(ctx)) { endEval(); return cached_; }
        return publish(fn_(std::get<Is>(vals)...));
    } else {
        const ValuePtr held[] = { std::get<Is>(inputs_)->eval(ctx)... };
        if (skipRecompute(ctx)) { endEval(); return cached_; }
        return publish(fn_(get_value<Ins>(held[Is])...));
    }
}

template<typename Out, typename... Ins>
template<std::size_t... Is>
std::vector<NodePtr> TweakableComputeNode<Out, Ins...>::collectInputs(
    std::index_sequence<Is...>) const
{
    return { std::get<Is>(inputs_)... };
}

// ComputeNode's step: the functor, at the values a reduction hands it, through
// a slot of the step's own. A reduction runs it only at a point where the node
// is not tweaked: tweaked, the node reads nothing, and is a constant there.
template<typename Out, typename... Ins>
class TweakableComputeNode<Out, Ins...>::Step final : public IReduceStep {
public:
    explicit Step(std::shared_ptr<const TweakableComputeNode> node) : node_(std::move(node)) {}

    ValuePtr apply(const ReduceInputs& in) override {
        return call(in, std::index_sequence_for<Ins...>{});
    }

private:
    template<std::size_t... Is>
    ValuePtr call([[maybe_unused]] const ReduceInputs& in, std::index_sequence<Is...>) {
        return slot_.emit(node_->fn_(get_value<Ins>(in[Is])...));
    }

    std::shared_ptr<const TweakableComputeNode> node_;
    ValueSlot<Out>                              slot_;
};

// Only a Lazy node gives a step: see ComputeNode::reduceStep().
template<typename Out, typename... Ins>
std::unique_ptr<IReduceStep> TweakableComputeNode<Out, Ins...>::reduceStep() {
    if (invalidationMode() != InvalidationMode::Lazy) return nullptr;
    return std::make_unique<Step>(this->shared_from_this());
}

// A frozen value depends on no input, so the node names none, as its partials()
// names none. A reduction then takes the frozen value as a constant and reads
// nothing above the node: the inputs the freeze is ignoring can be dirty.
template<typename Out, typename... Ins>
void TweakableComputeNode<Out, Ins...>::reduceReads(EvalContext& ctx, ReduceReads& out) {
    if (tweaked_) return;
    NodeBase::reduceReads(ctx, out);
}

// ─────────────────────────────────────────────────────────────────────────────
// ConditionNode
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<ConditionNode> ConditionNode::make(
    std::string name, const NodePtr& condition, const NodePtr& trueBranch, const NodePtr& falseBranch,
    EqualityPolicyPtr eq)
{
    if (!eq) eq = std::make_shared<AlwaysChangedPolicy>();
    auto self = std::shared_ptr<ConditionNode>(
        new ConditionNode(std::move(name), condition, trueBranch, falseBranch,
                          std::move(eq)));
    // Not wire(): the condition reaches the node itself, but each branch reaches
    // it through its listener, which drops what the branch not taken says.
    self->onTrue_  = std::make_shared<BranchListener>(self, true);
    self->onFalse_ = std::make_shared<BranchListener>(self, false);
    condition->addDownstream(self);
    trueBranch->addDownstream(self->onTrue_);
    falseBranch->addDownstream(self->onFalse_);
    return self;
}

// The one node that does NOT pull every declared input: only the taken branch is
// evaluated, so an untaken branch can be left stale. See the class comment.
//
// taken_ is set before the branch is pulled, so that a branch which changes as
// it is pulled is heard, as any input's change is. taken_ is out of date only
// once the condition has published a new value, which made this node Dirty, and
// a Dirty node drops whatever a listener passes on.
inline ValuePtr ConditionNode::eval(EvalContext& ctx) {
    if (!dirty() && !ctx.forceRecompute) return cached_;
    beginEval();
    const bool cond = get_value<bool>(condition_->eval(ctx));
    taken_ = cond;
    const ValuePtr newV = cond ? trueBranch_->eval(ctx) : falseBranch_->eval(ctx);
    if (skipRecompute(ctx)) {
        endEval();
        evaluationFinished(ctx);
        return cached_;
    }
    if (!eq_->equal(cached_, newV)) {
        cached_ = newV;
        notifyDownstream();
    }
    endEval();
    evaluationFinished(ctx);
    return cached_;
}

inline std::string ConditionNode::name() const { return name_; }

inline std::vector<NodePtr> ConditionNode::inputs() const {
    return { condition_, trueBranch_, falseBranch_ };
}

// The derivative of a selection is the derivative of the branch it took. The
// condition is a bool, so it has no partial, and the other branch gets no entry,
// so a pass never reads it. That is the property eval() keeps: an untaken branch
// may be stale, and reading it would evaluate it. The condition is pulled only
// to learn which branch was taken. The node is clean when a pass asks, so the
// pull returns the value its last eval() chose by.
inline bool ConditionNode::partials(EvalContext& ctx, aad::Partials& out) {
    const bool cond = get_value<bool>(condition_->eval(ctx));
    out.add(cond ? 1 : 2, 1.0);
    return true;
}

// Selection, at the values a reduction hands it. It returns the selected
// branch's value itself, as eval() publishes it, so it needs no slot. The input
// of the other branch is null here, because reduceReads() does not name it,
// unless an argument moves the condition: the reduction then hands it both.
class ConditionNode::Step final : public IReduceStep {
public:
    ValuePtr apply(const ReduceInputs& in) override {
        return in[get_value<bool>(in[0]) ? 1 : 2];
    }

    // 1 for the branch selected, as the node's own partials() says.
    bool partials(const ReduceInputs& in, aad::Partials& out) override {
        out.add(get_value<bool>(in[0]) ? 1 : 2, 1.0);
        return true;
    }
};

inline std::unique_ptr<IReduceStep> ConditionNode::reduceStep() { return std::make_unique<Step>(); }

// What eval() read. The condition is pulled only to learn which branch that
// was. The node is clean when a reduction asks, so the pull returns the value
// its last eval() chose by. The other branch is not named, so a reduction does
// not read it, unless an argument moves the condition, and then only once
// something has evaluated it: it may be stale, and reading it would evaluate it.
inline void ConditionNode::reduceReads(EvalContext& ctx, ReduceReads& out) {
    const bool cond = get_value<bool>(condition_->eval(ctx));
    out.decides(0);
    out.reads(cond ? 1 : 2);
}

// Lazy, fixed in the class: this is pure selection over three inputs, with no
// functor at all for an author to get wrong.
inline ConditionNode::ConditionNode(
    std::string name, NodePtr cond, NodePtr tb, NodePtr fb,
    EqualityPolicyPtr eq)
    : NodeBase(InvalidationMode::Lazy), name_(std::move(name)), condition_(std::move(cond))
    , trueBranch_(std::move(tb)), falseBranch_(std::move(fb)), eq_(std::move(eq)) {}

inline ConditionNode::BranchListener::BranchListener(
    std::weak_ptr<ConditionNode> owner, bool branch)
    : owner_(std::move(owner)), branch_(branch) {}

inline ValuePtr ConditionNode::BranchListener::eval(EvalContext&) {
    throw std::logic_error("ConditionNode: " + name() + " is not a node and has no value");
}

inline std::string ConditionNode::BranchListener::name() const {
    const auto owner = owner_.lock();
    return (owner ? owner->name() : std::string("a released node"))
         + (branch_ ? "'s true-branch listener" : "'s false-branch listener");
}

inline std::vector<NodePtr> ConditionNode::BranchListener::inputs() const { return {}; }

// The same kind passes on: a branch's "changed" is the node's "an input of mine
// changed", and its "maybe" the node's "maybe". The node's own state then does
// what it does for any input.
inline void ConditionNode::BranchListener::propagate(Dirtiness incoming) {
    const auto owner = owner_.lock();
    if (!owner || owner->taken_ != branch_) return;
    if (incoming == Dirtiness::Dirty) owner->invalidate();
    else                              owner->invalidateMaybe();
}

// ─────────────────────────────────────────────────────────────────────────────
// Graph
// ─────────────────────────────────────────────────────────────────────────────

inline void Graph::addNode(NodePtr node) { nodes_.push_back(std::move(node)); }
inline ValuePtr Graph::eval(const NodePtr& root) { EvalContext ctx; return root->eval(ctx); }
inline ValuePtr Graph::eval(const NodePtr& root, EvalContext ctx) { return root->eval(ctx); }

} // namespace dag
