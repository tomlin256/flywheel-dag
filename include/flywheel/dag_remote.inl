// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_remote.inl — implementation of dag_remote.hpp declarations.
// Included at the bottom of dag_remote.hpp; never include this file directly.

#pragma once

#include <algorithm>
#include <iterator>

#include <spdlog/spdlog.h>

namespace dag::remote {

// ─────────────────────────────────────────────────────────────────────────────
// protocol
// ─────────────────────────────────────────────────────────────────────────────

inline void protocol::writeHello(WireWriter& out, const Hello& hello) {
    out.u8(static_cast<std::uint8_t>(Message::Hello));
    out.u16(hello.version);
    out.text(hello.link);
    out.count(hello.exports.size());
    for (const Offer& offer : hello.exports) {
        out.text(offer.name);
        out.text(offer.type);
    }
    out.count(hello.imports.size());
    for (const Want& want : hello.imports) {
        out.text(want.name);
        out.text(want.type);
        out.u8(static_cast<std::uint8_t>(want.mode));
        out.u32(want.bound);
        out.u8(static_cast<std::uint8_t>(want.overflow));
    }
}

inline protocol::Hello protocol::readHello(WireReader& in) {
    Hello hello;
    hello.version = in.u16();
    // Another version may lay the rest out differently: it is not read, and the
    // version alone is the reason to refuse.
    if (hello.version != kProtocolVersion) return hello;
    in.text(hello.link);
    // An export is two counts at least, an import two counts and six bytes.
    hello.exports.resize(in.count(8));
    for (Offer& offer : hello.exports) {
        in.text(offer.name);
        in.text(offer.type);
    }
    hello.imports.resize(in.count(14));
    for (Want& want : hello.imports) {
        in.text(want.name);
        in.text(want.type);
        const std::uint8_t mode = in.u8();
        if (mode > static_cast<std::uint8_t>(EdgeMode::Queue))
            in.fail("holds " + std::to_string(mode) + " where an edge's mode is 0 or 1");
        want.mode = static_cast<EdgeMode>(mode);
        want.bound = in.u32();
        const std::uint8_t overflow = in.u8();
        if (overflow > static_cast<std::uint8_t>(Overflow::Detach))
            in.fail("holds " + std::to_string(overflow) + " where a queue's overflow is 0 or 1");
        want.overflow = static_cast<Overflow>(overflow);
    }
    in.expectDone();
    return hello;
}

inline void protocol::writeAccept(WireWriter& out) { out.u8(static_cast<std::uint8_t>(Message::Accept)); }

inline void protocol::writeRefuse(WireWriter& out, const std::string_view reason) {
    out.u8(static_cast<std::uint8_t>(Message::Refuse));
    out.text(reason);
}

inline void protocol::beginFrame(WireWriter& out, const std::uint64_t number, const std::size_t edges) {
    out.u8(static_cast<std::uint8_t>(Message::Frame));
    out.u64(number);
    out.count(edges);
}

// ─────────────────────────────────────────────────────────────────────────────
// RemoteInput<T>
// ─────────────────────────────────────────────────────────────────────────────

namespace detail {

template<typename T>
inline constexpr bool kIsOptional = false;
template<typename U>
inline constexpr bool kIsOptional<std::optional<U>> = true;

} // namespace detail

template<typename T>
RemoteInput<T>::RemoteInput(const std::string_view link, protocol::Want want, T absent, EqualityPolicyPtr eq,
                            const bool bare)
    : detail::ImportEdge(link, std::move(want))
    , name_(std::string(link).append(".").append(this->want().name))
    , value_(make_value(absent))
    , eq_(std::move(eq))
    , absent_(std::move(absent))
    , bare_(bare) {}

template<typename T>
const T& RemoteInput<T>::current() const { return get_value<T>(value_); }

template<typename T>
ValuePtr RemoteInput<T>::eval(EvalContext& ctx) {
    const bool sampled = dirty();
    markClean();
    if (sampled) evaluationFinished(ctx);
    return value_;
}

template<typename T>
std::string RemoteInput<T>::name() const { return name_; }

template<typename T>
std::vector<NodePtr> RemoteInput<T>::inputs() const { return {}; }

template<typename T>
detail::ImportEdge::Staged RemoteInput<T>::stage(WireReader& in) {
    // Decoded into storage the node keeps, so a T that owns heap reuses it.
    if constexpr (detail::kIsOptional<T>) {
        if (bare_) {
            // The edge carries the optional's value alone.
            if (!pending_) pending_.emplace();
            remote::decode<typename T::value_type>(in, *pending_);
        } else {
            remote::decode<T>(in, pending_);
        }
    } else {
        remote::decode<T>(in, pending_);
    }
    hasPending_ = true;
    toAbsent_ = false;
    return Staged::Ok;
}

template<typename T>
void RemoteInput<T>::stageAbsent() {
    hasPending_ = false;
    toAbsent_ = true;
}

template<typename T>
void RemoteInput<T>::take() {
    // Swap, not move: staged_ hands its storage back to pending_ for the next
    // decode, as AsyncInput::flush() does for the next post.
    if (hasPending_) {
        std::swap(pending_, staged_);
        took_ = Took::Value;
    } else {
        took_ = toAbsent_ ? Took::Absent : Took::Nothing;
    }
    hasPending_ = false;
    toAbsent_ = false;
}

template<typename T>
std::size_t RemoteInput<T>::publish() {
    if (took_ == Took::Nothing) return 0;
    const T& taken = took_ == Took::Value ? staged_ : absent_;
    took_ = Took::Nothing;
    auto next = slot_.emit(taken);
    if (eq_->equal(value_, next)) return 0;
    value_ = std::move(next);
    markDirty();
    notifyDownstream();
    return 1;
}

template<typename T>
bool RemoteInput<T>::record(WireWriter& out) const {
    if (took_ == Took::Nothing) return false;
    // A 1 and the value as the edge carries it, so that replay() reads it with
    // stage(); or a 0 for the absent value.
    if constexpr (detail::kIsOptional<T>) {
        if (bare_) {
            // The edge carries the optional's value alone, and the absent value is nullopt.
            if (took_ == Took::Value && staged_.has_value()) {
                out.u8(1);
                remote::encode<typename T::value_type>(out, *staged_);
            } else {
                out.u8(0);
            }
            return true;
        }
    }
    out.u8(took_ == Took::Value ? 1 : 0);
    if (took_ == Took::Value) remote::encode<T>(out, staged_);
    return true;
}

template<typename T>
void RemoteInput<T>::replay(WireReader& in) {
    const std::uint8_t held = in.u8();
    if (held > 1) in.fail("holds " + std::to_string(held) + " where an input's record is 0 or 1");
    if (held == 1) stage(in);
    else stageAbsent();
}

// ─────────────────────────────────────────────────────────────────────────────
// RemoteQueue<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
bool RemoteQueue<T>::givenSince(const ValuePtr& held) const {
    return value_ != held && !get_value<std::vector<T>>(value_).empty();
}

template<typename T>
RemoteQueue<T>::RemoteQueue(const std::string_view link, protocol::Want want)
    : detail::ImportEdge(link, std::move(want))
    , name_(std::string(link).append(".").append(this->want().name))
    , value_(make_value(std::vector<T>{}))
    , emptyValue_(value_) {}

template<typename T>
ValuePtr RemoteQueue<T>::eval(EvalContext& ctx) {
    const bool sampled = dirty();
    markClean();
    if (sampled) evaluationFinished(ctx);
    return value_;
}

template<typename T>
std::string RemoteQueue<T>::name() const { return name_; }

template<typename T>
std::vector<NodePtr> RemoteQueue<T>::inputs() const { return {}; }

template<typename T>
detail::ImportEdge::Staged RemoteQueue<T>::stage(WireReader& in) {
    const std::uint32_t lostBySender = in.u32();
    if (lostBySender != 0) dropped_.fetch_add(lostBySender, std::memory_order_relaxed);
    const std::size_t count = in.count();
    for (std::size_t i = 0; i < count; ++i) {
        if (pending_.size() >= want().bound) {
            if (want().overflow == Overflow::Detach) return Staged::Overflowed;
            pending_.erase(pending_.begin());
            dropped_.fetch_add(1, std::memory_order_relaxed);
        }
        pending_.emplace_back();
        remote::decode<T>(in, pending_.back());
    }
    return Staged::Ok;
}

template<typename T>
void RemoteQueue<T>::discard() { pending_.clear(); }

template<typename T>
void RemoteQueue<T>::take() { std::swap(pending_, drain_); }

template<typename T>
std::size_t RemoteQueue<T>::publish() {
    if (drain_.empty()) {
        settle();
        return 0;
    }
    const std::size_t count = drain_.size();
    // Moved out element by element, so that drain_ keeps its storage for the
    // next swap to hand back to pending_.
    value_ = make_value(std::vector<T>(std::make_move_iterator(drain_.begin()),
                                       std::make_move_iterator(drain_.end())));
    drain_.clear();
    markDirty();
    notifyDownstream();
    return count;
}

template<typename T>
bool RemoteQueue<T>::record(WireWriter& out) const {
    if (drain_.empty()) return false;
    // As a queue's part of a frame, so that replay() reads it with stage().
    out.u32(0);
    out.count(drain_.size());
    for (const T& value : drain_) remote::encode<T>(out, value);
    return true;
}

template<typename T>
void RemoteQueue<T>::replay(WireReader& in) {
    // A recorded batch was within the bound when it was taken.
    stage(in);
}

template<typename T>
void RemoteQueue<T>::settle() {
    // A node dirtied by another input still pulls this queue, and must read []
    // and not the batch it has already had.
    if (value_ != emptyValue_) value_ = emptyValue_;
}

// ─────────────────────────────────────────────────────────────────────────────
// Link — declarations
// ─────────────────────────────────────────────────────────────────────────────

inline Link::Link(const std::string_view endpoint, std::string name, TransportPtr transport)
    : name_(std::move(name))
    , ownPrefix_(std::string(name_).append(".@").append(endpoint).append("."))
    , what_("a message")
    , recordWhat_(std::string("link '").append(name_).append("': a replay record"))
    , transport_(std::move(transport))
    , status_(dag::Input<LinkStatus>::make(ownPrefix_ + "status")) {}

inline void Link::checkDeclaration(const std::string_view call, const std::string_view edge) const {
    const auto where = [&] {
        return std::string("dag::remote: link '").append(name_).append("': ").append(call).append("('")
            .append(edge).append("')");
    };
    if (wired_)
        throw std::logic_error(where().append(
            " after its endpoint was installed: declare every edge before Engine::install()"));
    if (edge.empty() || edge.front() == '@')
        throw std::invalid_argument(where().append(": an edge's name is not empty and does not start with '@'"));
    // A name is one edge of a link, whichever way it goes: both ends draw it
    // under that name, and a refusal names it.
    if (std::ranges::any_of(exports_, [&](const ExportPtr& e) { return e->offer().name == edge; }))
        throw std::invalid_argument(where().append(": this link already exports an edge of that name"));
    if (std::ranges::any_of(imports_, [&](const ImportPtr& e) { return e->want().name == edge; }))
        throw std::invalid_argument(where().append(": this link already imports an edge of that name"));
}

template<Wire T>
void Link::output(std::string edge, NodePtr node) {
    checkDeclaration("output", edge);
    if (!node)
        throw std::invalid_argument(std::string("dag::remote: link '").append(name_).append("': output('")
            .append(edge).append("'): null node"));
    exports_.push_back(std::make_shared<detail::TypedExport<T>>(
        protocol::Offer{std::move(edge), wireName<T>()}, std::move(node)));
}

template<Wire T>
RemoteInputPtr<T> Link::input(std::string edge, T absent, EqualityPolicyPtr eq) {
    checkDeclaration("input", edge);
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<T>>();
    protocol::Want want{std::move(edge), wireName<T>(), EdgeMode::Input, 0, Overflow::DropOldest};
    RemoteInputPtr<T> node(new RemoteInput<T>(name_, std::move(want), std::move(absent), std::move(eq), false));
    imports_.push_back(node);
    return node;
}

template<Wire T>
RemoteInputPtr<std::optional<T>> Link::optionalInput(std::string edge, EqualityPolicyPtr eq) {
    checkDeclaration("optionalInput", edge);
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<std::optional<T>>>();
    protocol::Want want{std::move(edge), wireName<T>(), EdgeMode::Input, 0, Overflow::DropOldest};
    RemoteInputPtr<std::optional<T>> node(
        new RemoteInput<std::optional<T>>(name_, std::move(want), std::nullopt, std::move(eq), true));
    imports_.push_back(node);
    return node;
}

template<Wire T>
RemoteQueuePtr<T> Link::queue(std::string edge, const std::size_t maxQueueSize, const Overflow overflow) {
    checkDeclaration("queue", edge);
    if (maxQueueSize == 0 || maxQueueSize > WireWriter::kMaxCount)
        throw std::invalid_argument(std::string("dag::remote: link '").append(name_).append("': queue('")
            .append(edge).append("'): maxQueueSize must be at least 1 and fit 32 bits"));
    protocol::Want want{std::move(edge), wireName<T>(), EdgeMode::Queue,
                        static_cast<std::uint32_t>(maxQueueSize), overflow};
    RemoteQueuePtr<T> node(new RemoteQueue<T>(name_, std::move(want)));
    imports_.push_back(node);
    return node;
}

inline NodePtr Link::statusNode() const { return status_; }
inline LinkStatus Link::status() const { return status_->get(); }

inline std::string Link::refusal() const {
    const std::lock_guard lock(mu_);
    return refusal_;
}

inline void Link::prepare() {
    protocol::Hello hello;
    hello.link = name_;
    std::vector<NodePtr> exported;
    std::vector<std::string> ends;
    for (const ExportPtr& edge : exports_) {
        hello.exports.push_back(edge->offer());
        exported.push_back(edge->node());
        ends.push_back(std::string(name_).append("/").append(edge->offer().name));
    }
    for (const ImportPtr& edge : imports_) hello.imports.push_back(edge->want());
    wired_ = true;
    frame_ = std::make_shared<detail::FrameNode>(ownPrefix_ + "out", weak_from_this(), exported, std::move(ends));
    dag::wire(frame_, exported);
    const std::lock_guard lock(mu_);
    outgoing_.resize(exports_.size());
    hello_.clear();
    WireWriter out(hello_);
    protocol::writeHello(out, hello);
}

inline void Link::open() {
    // Outside the lock: a transport may call onUp() before open() returns.
    ChannelPtr channel = transport_->open(name_, shared_from_this());
    const std::lock_guard lock(mu_);
    channel_ = std::move(channel);
}

// ─────────────────────────────────────────────────────────────────────────────
// Link — the eval thread
// ─────────────────────────────────────────────────────────────────────────────

inline std::size_t Link::flush() {
    // arrivals_ says whether anything is staged, and a flush that finds it clear
    // takes no lock. What a racing transport thread stages after this read sets
    // the flag and calls the wake hook, so the next cycle applies it.
    if (!arrivals_.load(std::memory_order_relaxed)) {
        if (queuesHold_) {
            for (const ImportPtr& edge : imports_) edge->settle();
            queuesHold_ = false;
        }
        return 0;
    }
    return applyArrivals();
}

inline std::size_t Link::applyArrivals() {
    LinkStatus status;
    bool resend = false;
    std::uint64_t session = 0;
    {
        const std::lock_guard lock(mu_);
        arrivals_.store(false, std::memory_order_relaxed);
        for (const ImportPtr& edge : imports_) edge->take();
        status = staged_;
        resend = std::exchange(resendWanted_, false);
        session = session_;
    }
    // The peer has just joined: this cycle's frame is this end's whole state.
    if (resend) frame_->requestResend(session);
    if (tap_) {
        // After take() and before publish(), which uses up what take() moved.
        record_.clear();
        WireWriter out(record_);
        out.u8(static_cast<std::uint8_t>(status.state));
        out.u64(status.attaches);
        const std::size_t countAt = out.size();
        out.u32(0);
        std::uint32_t edges = 0;
        for (std::size_t place = 0; place < imports_.size(); ++place) {
            const std::size_t edgeAt = record_.size();
            out.u32(static_cast<std::uint32_t>(place));
            if (imports_[place]->record(out)) ++edges;
            else record_.resize(edgeAt);
        }
        out.patchU32(countAt, edges);
        if (edges != 0 || status != status_->get()) tap_(record_);
    }
    std::size_t fired = 0;
    for (const ImportPtr& edge : imports_) fired += edge->publish();
    queuesHold_ = true;
    // In the same flush as the values: a graph sees a peer arrive with its
    // values and go with them.
    if (status != status_->get()) {
        status_->set(status);
        ++fired;
    }
    return fired;
}

inline void Link::setTap(std::function<void(ByteSpan record)> tap) { tap_ = std::move(tap); }

inline void Link::replay(const ByteSpan record) {
    const std::lock_guard lock(mu_);
    WireReader in(record, recordWhat_);
    const std::uint8_t state = in.u8();
    if (state > static_cast<std::uint8_t>(LinkState::Refused))
        in.fail("holds " + std::to_string(state) + " where a link's state is 0, 1 or 2");
    const std::uint64_t attaches = in.u64();
    const std::size_t edges = in.count(5);
    for (std::size_t i = 0; i < edges; ++i) {
        const std::size_t place = in.u32();
        if (place >= imports_.size())
            in.fail("names import " + std::to_string(place) + " of " + std::to_string(imports_.size()));
        imports_[place]->replay(in);
    }
    in.expectDone();
    staged_ = LinkStatus{static_cast<LinkState>(state), attaches};
    arrivals_.store(true, std::memory_order_relaxed);
}

inline std::string Link::replaySignature() const {
    std::string signature;
    for (const ImportPtr& edge : imports_) {
        const protocol::Want& want = edge->want();
        if (!signature.empty()) signature += ';';
        signature.append(want.name).append(":").append(want.type);
        signature.append(want.mode == EdgeMode::Input ? ":input" : ":queue");
    }
    return signature;
}

inline std::size_t Link::pendingCount() const { return arrivals_.load(std::memory_order_relaxed) ? 1 : 0; }
inline std::string Link::name() const { return name_; }
inline void Link::setWakeHook(std::function<void()> hook) { wakeHook_ = std::move(hook); }

inline void Link::wake() const {
    if (wakeHook_) wakeHook_();
}

// ─────────────────────────────────────────────────────────────────────────────
// Link — the transport's thread
// ─────────────────────────────────────────────────────────────────────────────

inline void Link::beginSession() {
    ++session_;
    peerSaidHello_ = false;
    weAccepted_ = false;
    peerAccepted_ = false;
    joined_ = false;
    refused_ = false;
    lastFrame_ = 0;
    control_.clear();
    for (Outgoing& out : outgoing_) {
        out.wanted = false;
        out.hasLatest = false;
        out.lost = 0;
        for (Bytes& value : out.values) spare_.push_back(std::move(value));
        out.values.clear();
    }
    resendWanted_ = false;
    fullStaged_ = false;
    owed_ = false;
    framesSent_ = 0;
}

inline void Link::stageNotAttached(const LinkState state) {
    staged_.state = state;
    for (const ImportPtr& edge : imports_) edge->stageAbsent();
    arrivals_.store(true, std::memory_order_relaxed);
}

inline void Link::queueControl(const protocol::Message kind, const std::string_view text) {
    Bytes message;
    WireWriter out(message);
    if (kind == protocol::Message::Accept) protocol::writeAccept(out);
    else protocol::writeRefuse(out, text);
    control_.push_back(std::move(message));
}

inline void Link::refuse(std::string reason) {
    spdlog::warn("dag::remote: link '{}' refused its peer: {}", name_, reason);
    refused_ = true;
    joined_ = false;
    queueControl(protocol::Message::Refuse, reason);
    refusal_ = std::move(reason);
    // What a broken frame staged before it broke goes with it.
    for (const ImportPtr& edge : imports_) edge->discard();
    stageNotAttached(LinkState::Refused);
}

inline std::string Link::mismatch(const protocol::Hello& peer) const {
    if (peer.version != kProtocolVersion)
        return "the peer speaks protocol version " + std::to_string(peer.version) + " and this end speaks "
            + std::to_string(kProtocolVersion);
    if (peer.link != name_)
        return "the peer's hello is for link '" + peer.link + "' and this end is link '" + name_ + "'";
    for (const ImportPtr& edge : imports_) {
        const protocol::Want& want = edge->want();
        const auto offer = std::ranges::find(peer.exports, want.name, &protocol::Offer::name);
        const std::string mine = "this end imports '" + want.name + "' as " + want.type;
        if (offer == peer.exports.end()) return mine + " and the peer exports no edge of that name";
        if (offer->type != want.type) return mine + " and the peer exports it as " + offer->type;
    }
    for (const protocol::Want& want : peer.imports) {
        const auto edge = std::ranges::find(exports_, want.name, [](const ExportPtr& e) { return e->offer().name; });
        const std::string theirs = "the peer imports '" + want.name + "' as " + want.type;
        if (edge == exports_.end()) return theirs + " and this end exports no edge of that name";
        if ((*edge)->offer().type != want.type) return theirs + " and this end exports it as " + (*edge)->offer().type;
        if (want.mode == EdgeMode::Queue && want.bound == 0)
            return "the peer imports '" + want.name + "' as a queue that holds nothing";
    }
    return {};
}

inline void Link::handleHello(WireReader& in) {
    if (peerSaidHello_) in.fail("is a second hello");
    const protocol::Hello peer = protocol::readHello(in);
    peerSaidHello_ = true;
    std::string reason = mismatch(peer);
    if (!reason.empty()) {
        refuse(std::move(reason));
        return;
    }
    weAccepted_ = true;
    queueControl(protocol::Message::Accept);
    bindExports(peer);
    join();
}

inline void Link::bindExports(const protocol::Hello& peer) {
    for (std::size_t place = 0; place < peer.imports.size(); ++place) {
        const protocol::Want& want = peer.imports[place];
        const auto edge = std::ranges::find(exports_, want.name, [](const ExportPtr& e) { return e->offer().name; });
        Outgoing& out = outgoing_[static_cast<std::size_t>(edge - exports_.begin())];
        out.wanted = true;
        out.index = static_cast<std::uint32_t>(place);
        out.mode = want.mode;
        out.bound = want.bound;
        out.overflow = want.overflow;
    }
}

inline void Link::join() {
    if (!weAccepted_ || !peerAccepted_ || joined_) return;
    joined_ = true;
    // The frame node writes this end's whole state on the eval thread, which
    // the next flush asks it for: wake the engine for that cycle.
    resendWanted_ = true;
    arrivals_.store(true, std::memory_order_relaxed);
}

inline const detail::ImportEdge* Link::handleFrame(WireReader& in) {
    if (!joined_) in.fail("is a frame before the attach");
    const std::uint64_t number = in.u64();
    if (number != lastFrame_ + 1)
        in.fail("is frame " + std::to_string(number) + " after frame " + std::to_string(lastFrame_)
                + ": the transport lost or repeated a message");
    const std::size_t edges = in.count(4);
    for (std::size_t i = 0; i < edges; ++i) {
        const std::size_t index = in.u32();
        if (index >= imports_.size())
            in.fail("names import " + std::to_string(index) + " of " + std::to_string(imports_.size()));
        if (imports_[index]->stage(in) == detail::ImportEdge::Staged::Overflowed) return imports_[index].get();
    }
    in.expectDone();
    lastFrame_ = number;
    // The first frame after an attach is the peer's whole state: the link is
    // attached once it is staged, and not before.
    if (number == 1) {
        staged_.state = LinkState::Attached;
        ++staged_.attaches;
    }
    arrivals_.store(true, std::memory_order_relaxed);
    return nullptr;
}

inline const detail::ImportEdge* Link::handle(const ByteSpan message) {
    WireReader in(message, what_);
    const std::uint8_t kind = in.u8();
    // A refused link reads nothing more until the transport parts the ends.
    if (refused_) return nullptr;
    switch (kind) {
        case static_cast<std::uint8_t>(protocol::Message::Hello):
            handleHello(in);
            return nullptr;
        case static_cast<std::uint8_t>(protocol::Message::Accept):
            in.expectDone();
            if (!peerSaidHello_) in.fail("is an accept before the peer's hello");
            if (peerAccepted_) in.fail("is a second accept");
            peerAccepted_ = true;
            join();
            return nullptr;
        case static_cast<std::uint8_t>(protocol::Message::Refuse): {
            std::string reason = in.text();
            in.expectDone();
            spdlog::warn("dag::remote: link '{}' was refused by its peer: {}", name_, reason);
            refused_ = true;
            joined_ = false;
            refusal_ = std::string("the peer refused: ").append(reason);
            for (const ImportPtr& edge : imports_) edge->discard();
            stageNotAttached(LinkState::Refused);
            return nullptr;
        }
        case static_cast<std::uint8_t>(protocol::Message::Frame):
            return handleFrame(in);
        default:
            in.fail("starts with byte " + std::to_string(kind) + ", which is no message");
    }
}

inline void Link::onUp(IChannel& channel) {
    {
        const std::lock_guard lock(mu_);
        beginSession();
        control_.push_back(hello_);
    }
    pumpOut(channel);
}

inline void Link::onMessage(IChannel& channel, const ByteSpan message) {
    const detail::ImportEdge* full = nullptr;
    {
        const std::lock_guard lock(mu_);
        try {
            full = handle(message);
        } catch (const WireError& e) {
            // The reason without WireError's own prefix: the log line and the
            // peer's both say whose it is.
            std::string_view reason = e.what();
            constexpr std::string_view prefix = "dag::remote: ";
            if (reason.starts_with(prefix)) reason.remove_prefix(prefix.size());
            if (!refused_) refuse(std::string(reason));
        }
    }
    if (full != nullptr) {
        spdlog::warn("dag::remote: link '{}': queue '{}' is full at {} and is declared Overflow::Detach: "
                     "detaching, to attach again from the peer's current state",
                     name_, full->want().name, full->want().bound);
        bounce(channel);
    } else {
        pumpOut(channel);
    }
    if (arrivals_.load(std::memory_order_relaxed)) wake();
}

inline void Link::onWritable(IChannel& channel) { pumpOut(channel); }

inline void Link::onDown() {
    {
        const std::lock_guard lock(mu_);
        beginSession();
        stageNotAttached(LinkState::Absent);
    }
    wake();
}

inline void Link::pumpOut(IChannel& channel) {
    std::unique_lock lock(mu_);
    // One sender at a time, so that messages leave in the order they were queued.
    // The thread that is sending takes what this one would have.
    if (sending_) return;
    for (;;) {
        // A hello, an accept or a refusal first, then the frame the outbox makes.
        Bytes control;
        bool frame = false;
        if (!control_.empty()) {
            control = std::move(control_.front());
            control_.erase(control_.begin());
        } else if (buildFrame()) {
            frame = true;
        } else {
            return;
        }
        const std::uint64_t session = session_;
        sending_ = true;
        lock.unlock();
        bool sent = false;
        try {
            // Outside the lock: a transport may call back into this link from
            // inside send(). wire_ is this thread's while sending_ is set.
            sent = channel.send(frame ? ByteSpan(wire_) : ByteSpan(control));
        } catch (...) {
            lock.lock();
            sending_ = false;
            throw;
        }
        lock.lock();
        sending_ = false;
        // The ends parted while this was being sent: what it was is void, and the
        // new joining's hello may be waiting behind it.
        if (session != session_) continue;
        if (!sent) {
            // No room, or down: onWritable() or onUp() comes. A frame stays in
            // the outbox, which the next attempt builds from again.
            if (!frame) control_.insert(control_.begin(), std::move(control));
            return;
        }
        if (frame) frameSent();
    }
}

inline void Link::bounce(IChannel& channel) {
    channel.close();
    {
        // close() tells this end nothing more, so the link parts itself.
        const std::lock_guard lock(mu_);
        beginSession();
        for (const ImportPtr& edge : imports_) edge->discard();
        stageNotAttached(LinkState::Absent);
    }
    ChannelPtr next = transport_->open(name_, shared_from_this());
    {
        const std::lock_guard lock(mu_);
        channel_.swap(next);
    }
    // `next` is the channel this end left: let go of outside the lock.
    wake();
}

// ─────────────────────────────────────────────────────────────────────────────
// Link — sending
// ─────────────────────────────────────────────────────────────────────────────

inline Bytes Link::spareBytes() {
    Bytes bytes;
    if (!spare_.empty()) {
        bytes = std::move(spare_.back());
        spare_.pop_back();
        bytes.clear();
    }
    return bytes;
}

inline void Link::stageLatest(const std::size_t place, const ValuePtr& value) {
    Outgoing& out = outgoing_[place];
    out.latest.clear();
    WireWriter writer(out.latest);
    exports_[place]->encode(writer, value);
    out.hasLatest = true;
    ++out.version;
}

inline Link::StageResult Link::stage(const std::span<const std::size_t> changed,
                                     const std::span<const ValuePtr> values, const bool resend,
                                     const std::uint64_t resendSession) {
    const std::lock_guard lock(mu_);
    if (!joined_) return {};
    // The whole state, for the joining the flush saw. If the ends have parted
    // and joined again since, that joining's own request is on its way.
    const bool whole = resend && resendSession == session_;
    if (whole) {
        fullStaged_ = true;
        owed_ = true;
        for (std::size_t place = 0; place < outgoing_.size(); ++place)
            if (outgoing_[place].wanted && outgoing_[place].mode == EdgeMode::Input) stageLatest(place, values[place]);
    }
    // Until the whole state is staged a change is not: the whole state will
    // carry it.
    if (!fullStaged_) return {};
    bool staged = whole;
    for (const std::size_t place : changed) {
        Outgoing& out = outgoing_[place];
        if (!out.wanted) continue;
        staged = true;
        if (out.mode == EdgeMode::Input) {
            if (!whole) stageLatest(place, values[place]);
            continue;
        }
        if (out.values.size() >= out.bound) {
            if (out.overflow == Overflow::Detach) return {false, exports_[place].get()};
            spare_.push_back(std::move(out.values.front()));
            out.values.erase(out.values.begin());
            ++out.lost;
        }
        Bytes bytes = spareBytes();
        WireWriter writer(bytes);
        exports_[place]->encode(writer, values[place]);
        out.values.push_back(std::move(bytes));
    }
    return {staged, nullptr};
}

inline bool Link::buildFrame() {
    if (!joined_ || !fullStaged_) return false;
    std::size_t edges = 0;
    for (Outgoing& out : outgoing_) {
        out.inFrame = out.wanted
            && (out.mode == EdgeMode::Input ? out.hasLatest : (!out.values.empty() || out.lost != 0));
        if (out.inFrame) ++edges;
    }
    if (edges == 0 && !owed_) return false;
    wire_.clear();
    WireWriter writer(wire_);
    protocol::beginFrame(writer, framesSent_ + 1, edges);
    for (Outgoing& out : outgoing_) {
        if (!out.inFrame) continue;
        writer.u32(out.index);
        if (out.mode == EdgeMode::Input) {
            writer.raw(out.latest);
            out.builtVersion = out.version;
        } else {
            writer.u32(out.lost);
            writer.count(out.values.size());
            for (const Bytes& value : out.values) writer.raw(value);
            out.builtCount = out.values.size();
            out.builtLost = out.lost;
        }
    }
    return true;
}

inline void Link::frameSent() {
    ++framesSent_;
    owed_ = false;
    for (Outgoing& out : outgoing_) {
        if (!out.inFrame) continue;
        out.inFrame = false;
        if (out.mode == EdgeMode::Input) {
            // A value staged while the frame was being sent is still unsent.
            if (out.version == out.builtVersion) out.hasLatest = false;
        } else {
            const auto sentEnd = out.values.begin() + static_cast<std::ptrdiff_t>(out.builtCount);
            for (auto value = out.values.begin(); value != sentEnd; ++value) spare_.push_back(std::move(*value));
            out.values.erase(out.values.begin(), sentEnd);
            out.lost -= out.builtLost;
        }
    }
}

inline void Link::sendFrames() {
    ChannelPtr channel;
    {
        const std::lock_guard lock(mu_);
        channel = channel_;
    }
    if (channel) pumpOut(*channel);
}

inline void Link::detach(const detail::ExportEdge& full) {
    spdlog::warn("dag::remote: link '{}': the peer has not taken the values of queue '{}', which it declared "
                 "Overflow::Detach: detaching, to attach again from this end's current state",
                 name_, full.offer().name);
    ChannelPtr channel;
    {
        const std::lock_guard lock(mu_);
        channel = channel_;
    }
    if (channel) bounce(*channel);
}

// ─────────────────────────────────────────────────────────────────────────────
// FrameNode
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
void detail::TypedExport<T>::encode(WireWriter& out, const ValuePtr& value) const {
    remote::encode<T>(out, get_value<T>(value));
}

inline detail::ImportEdge::ImportEdge(const std::string_view link, protocol::Want want)
    : want_(std::move(want)), drawnAs_(std::string(link).append("/").append(want_.name)) {}

inline detail::FrameNode::FrameNode(std::string name, std::weak_ptr<Link> link, std::vector<NodePtr> exported,
                                    std::vector<std::string> ends)
    : name_(std::move(name))
    , link_(std::move(link))
    , exported_(std::move(exported))
    , ends_(std::move(ends))
    , sent_(exported_.size())
    , fresh_(exported_.size())
    , value_(make_value(std::uint64_t{0})) {
    changed_.reserve(exported_.size());
}

inline std::vector<RemoteEnd> detail::FrameNode::remoteEnds() const {
    std::vector<RemoteEnd> ends;
    ends.reserve(exported_.size());
    for (std::size_t i = 0; i < exported_.size(); ++i) ends.push_back({ends_[i], exported_[i]});
    return ends;
}

inline void detail::FrameNode::requestResend(const std::uint64_t session) {
    resend_ = true;
    resendSession_ = session;
    invalidate();
}

inline ValuePtr detail::FrameNode::eval(EvalContext& ctx) {
    beginEval();
    // Pulled before anything is kept: an input that throws leaves sent_ and
    // resend_ as they were, and this node dirty, so the next cycle sends what
    // this one would have.
    for (std::size_t place = 0; place < exported_.size(); ++place) fresh_[place] = exported_[place]->eval(ctx);
    endEval();
    changed_.clear();
    for (std::size_t place = 0; place < exported_.size(); ++place) {
        // Identity, as the engine tells an output's new value: a node gives a
        // new pointer exactly when its equality policy says the value moved.
        if (fresh_[place] != sent_[place]) {
            sent_[place] = std::move(fresh_[place]);
            changed_.push_back(place);
        }
        fresh_[place].reset();
    }
    const bool resend = std::exchange(resend_, false);
    if (!resend && changed_.empty()) return value_;
    const std::shared_ptr<Link> link = link_.lock();
    if (!link) return value_;
    const Link::StageResult staged = link->stage(changed_, sent_, resend, resendSession_);
    if (staged.full != nullptr) link->detach(*staged.full);
    else if (staged.send) value_ = slot_.emit(++frames_);
    return value_;
}

// ─────────────────────────────────────────────────────────────────────────────
// Endpoint
// ─────────────────────────────────────────────────────────────────────────────

inline Endpoint::Endpoint(std::string name, TransportPtr transport)
    : name_(std::move(name)), transport_(std::move(transport)) {}

inline std::shared_ptr<Endpoint> Endpoint::make(std::string name, TransportPtr transport) {
    if (!transport)
        throw std::invalid_argument("dag::remote: endpoint '" + name + "': null transport");
    return std::shared_ptr<Endpoint>(new Endpoint(std::move(name), std::move(transport)));
}

inline LinkPtr Endpoint::link(const std::string_view name) {
    const auto held = std::ranges::find(links_, name, &Link::linkName);
    if (held != links_.end()) return *held;
    const auto where = [&] {
        return std::string("dag::remote: endpoint '").append(name_).append("': link('").append(name).append("')");
    };
    if (wired_)
        throw std::logic_error(where().append(
            " after the endpoint was installed: declare every link before Engine::install()"));
    if (name.empty()) throw std::invalid_argument(where().append(": a link's name is not empty"));
    links_.push_back(LinkPtr(new Link(name_, std::string(name), transport_)));
    return links_.back();
}

inline std::string Endpoint::name() const { return name_; }

inline void Endpoint::wire(async::Engine& engine) {
    wired_ = true;
    for (const LinkPtr& link : links_) {
        link->prepare();
        // A source and an output first, so that the link has its wake hook
        // before the transport can call it.
        engine.addSource(link);
        engine.addOutput(link->frame_, [link](const ValuePtr&) { link->sendFrames(); });
        link->open();
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// LinkReplay
// ─────────────────────────────────────────────────────────────────────────────

inline LinkReplay::LinkReplay(LinkPtr link, std::vector<Record> records, async::ReplayCoordinatorPtr coordinator)
    : link_(std::move(link)), records_(std::move(records)), coordinator_(std::move(coordinator)) {}

inline std::shared_ptr<LinkReplay> LinkReplay::make(LinkPtr link, const std::string_view signature,
                                                    std::vector<Record> records,
                                                    async::ReplayCoordinatorPtr coordinator) {
    if (!link || !coordinator) throw std::invalid_argument("dag::remote: LinkReplay::make: null link or coordinator");
    const std::string now = link->replaySignature();
    if (signature != now)
        throw std::invalid_argument(std::string("dag::remote: link '").append(link->linkName())
            .append("': these records were taken from a link that imported '").append(signature)
            .append("', and this one imports '").append(now).append("'"));
    return std::shared_ptr<LinkReplay>(new LinkReplay(std::move(link), std::move(records), std::move(coordinator)));
}

inline std::size_t LinkReplay::flush() {
    if (cursor_ >= records_.size() || records_[cursor_].seq != coordinator_->currentSeq()) return 0;
    link_->replay(records_[cursor_].value);
    ++cursor_;
    return 1;
}

inline std::size_t LinkReplay::pendingCount() const { return records_.size() - cursor_; }
inline std::string LinkReplay::name() const { return link_->linkName() + ".@replay"; }
inline void LinkReplay::setWakeHook(std::function<void()> hook) { wakeHook_ = std::move(hook); }

} // namespace dag::remote
