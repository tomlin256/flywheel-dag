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

template<typename T>
RemoteInput<T>::RemoteInput(std::string nodeName, protocol::Want want, T absent, EqualityPolicyPtr eq)
    : detail::ImportEdge(std::move(want))
    , name_(std::move(nodeName))
    , value_(make_value(absent))
    , eq_(std::move(eq))
    , absent_(std::move(absent)) {}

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
    remote::decode<T>(in, pending_);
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

// ─────────────────────────────────────────────────────────────────────────────
// RemoteQueue<T>
// ─────────────────────────────────────────────────────────────────────────────

template<typename T>
RemoteQueue<T>::RemoteQueue(std::string nodeName, protocol::Want want)
    : detail::ImportEdge(std::move(want))
    , name_(std::move(nodeName))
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
void RemoteQueue<T>::settle() {
    // A node dirtied by another input still pulls this queue, and must read []
    // and not the batch it has already had.
    if (value_ != emptyValue_) value_ = emptyValue_;
}

// ─────────────────────────────────────────────────────────────────────────────
// Link — declarations
// ─────────────────────────────────────────────────────────────────────────────

inline Link::Link(std::string name, TransportPtr transport)
    : name_(std::move(name))
    , what_("a message")
    , transport_(std::move(transport))
    , status_(dag::Input<LinkStatus>::make(name_ + ".@status")) {}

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
    const bool repeat = std::ranges::any_of(imports_, [&](const ImportPtr& e) { return e->want().name == edge; });
    if (repeat) throw std::invalid_argument(where().append(": this link already imports an edge of that name"));
}

template<Wire T>
RemoteInputPtr<T> Link::input(std::string edge, T absent, EqualityPolicyPtr eq) {
    checkDeclaration("input", edge);
    if (!eq) eq = std::make_shared<TypedEqualityPolicy<T>>();
    std::string nodeName = std::string(name_).append(".").append(edge);
    protocol::Want want{std::move(edge), wireName<T>(), EdgeMode::Input, 0, Overflow::DropOldest};
    RemoteInputPtr<T> node(
        new RemoteInput<T>(std::move(nodeName), std::move(want), std::move(absent), std::move(eq)));
    imports_.push_back(node);
    return node;
}

template<Wire T>
RemoteQueuePtr<T> Link::queue(std::string edge, const std::size_t maxQueueSize, const Overflow overflow) {
    checkDeclaration("queue", edge);
    if (maxQueueSize == 0 || maxQueueSize > WireWriter::kMaxCount)
        throw std::invalid_argument(std::string("dag::remote: link '").append(name_).append("': queue('")
            .append(edge).append("'): maxQueueSize must be at least 1 and fit 32 bits"));
    std::string nodeName = std::string(name_).append(".").append(edge);
    protocol::Want want{std::move(edge), wireName<T>(), EdgeMode::Queue,
                        static_cast<std::uint32_t>(maxQueueSize), overflow};
    RemoteQueuePtr<T> node(new RemoteQueue<T>(std::move(nodeName), std::move(want)));
    imports_.push_back(node);
    return node;
}

inline NodePtr Link::statusNode() const { return status_; }
inline LinkStatus Link::status() const { return status_->get(); }

inline std::string Link::refusal() const {
    const std::lock_guard lock(mu_);
    return refusal_;
}

inline void Link::open() {
    protocol::Hello hello;
    hello.link = name_;
    for (const ImportPtr& edge : imports_) hello.imports.push_back(edge->want());
    wired_ = true;
    {
        const std::lock_guard lock(mu_);
        hello_.clear();
        WireWriter out(hello_);
        protocol::writeHello(out, hello);
    }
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
    {
        const std::lock_guard lock(mu_);
        arrivals_.store(false, std::memory_order_relaxed);
        for (const ImportPtr& edge : imports_) edge->take();
        status = staged_;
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
    if (!peer.imports.empty()) {
        const protocol::Want& want = peer.imports.front();
        return "the peer imports '" + want.name + "' as " + want.type + " and this end exports no edge of that name";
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
    joined_ = peerAccepted_;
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
            joined_ = weAccepted_;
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
    if (full != nullptr) bounce(channel, *full);
    else pumpOut(channel);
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
    while (!control_.empty()) {
        Bytes message = std::move(control_.front());
        control_.erase(control_.begin());
        const std::uint64_t session = session_;
        sending_ = true;
        lock.unlock();
        bool sent = false;
        try {
            // Outside the lock: a transport may call back into this link from
            // inside send().
            sent = channel.send(message);
        } catch (...) {
            lock.lock();
            sending_ = false;
            throw;
        }
        lock.lock();
        sending_ = false;
        if (!sent) {
            // No room, or down. Kept for onWritable(), unless the link has parted
            // since: a new joining starts with its own hello.
            if (session == session_) control_.insert(control_.begin(), std::move(message));
            return;
        }
    }
}

inline void Link::bounce(IChannel& channel, const detail::ImportEdge& full) {
    spdlog::warn("dag::remote: link '{}': queue '{}' is full at {} and is declared Overflow::Detach: "
                 "detaching, to attach again from the peer's current state",
                 name_, full.want().name, full.want().bound);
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
    links_.push_back(LinkPtr(new Link(std::string(name), transport_)));
    return links_.back();
}

inline std::string Endpoint::name() const { return name_; }

inline void Endpoint::wire(async::Engine& engine) {
    wired_ = true;
    for (const LinkPtr& link : links_) {
        // A source first, so that the link has its wake hook before the
        // transport can call it.
        engine.addSource(link);
        link->open();
    }
}

} // namespace dag::remote
