// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

// dag_remote_local_socket.inl — implementation of dag_remote_local_socket.hpp declarations.
// Included at the bottom of dag_remote_local_socket.hpp; never include this file directly.

#pragma once

namespace dag::remote {

namespace detail {

/// The first bytes of both halves of a preamble.
inline constexpr std::array<std::byte, 4> kLocalSocketMagic{std::byte{'F'}, std::byte{'W'}, std::byte{'D'},
                                                            std::byte{'L'}};

#ifdef MSG_NOSIGNAL
inline constexpr int kLocalSocketSendFlags = MSG_NOSIGNAL;
#else
inline constexpr int kLocalSocketSendFlags = 0;   // SO_NOSIGPIPE is set on the socket instead
#endif

/// A send() or recv() that found the socket full or empty, not broken.
inline bool wouldBlock(const int error) noexcept {
    return error == EAGAIN || error == EWOULDBLOCK || error == ENOBUFS;
}

inline LocalSocketOptions::Duration requiredDuration(const std::optional<LocalSocketOptions::Duration>& value,
                                                     const std::string_view field, const std::string_view meaning,
                                                     const std::string_view call) {
    if (!value)
        throw std::invalid_argument(std::string("LocalSocketTransport::").append(call)
                                        .append(": LocalSocketOptions::").append(field)
                                        .append(" is not set: give ").append(meaning));
    if (*value <= LocalSocketOptions::Duration::zero())
        throw std::invalid_argument(std::string("LocalSocketTransport::").append(call)
                                        .append(": LocalSocketOptions::").append(field)
                                        .append(" must be more than zero"));
    return *value;
}

} // namespace detail

// ─────────────────────────────────────────────────────────────────────────────
// LocalSocketTransport
// ─────────────────────────────────────────────────────────────────────────────

inline std::shared_ptr<LocalSocketTransport> LocalSocketTransport::listen(const std::string_view path,
                                                                          const LocalSocketOptions& options) {
    return make(Core::Role::Listener, path, options, "listen");
}

inline std::shared_ptr<LocalSocketTransport> LocalSocketTransport::connect(const std::string_view path,
                                                                           const LocalSocketOptions& options) {
    return make(Core::Role::Connector, path, options, "connect");
}

inline std::shared_ptr<LocalSocketTransport> LocalSocketTransport::make(const Core::Role role,
                                                                        const std::string_view path,
                                                                        const LocalSocketOptions& options,
                                                                        const std::string_view call) {
    auto core = std::make_shared<Core>(role, path, options, call);
    std::shared_ptr<LocalSocketTransport> transport(new LocalSocketTransport(core));
    // The thread shares the core and not the transport, which it would keep alive.
    if (options.drive == LocalSocketOptions::Drive::Thread)
        transport->thread_ = std::thread([core = std::move(core)] { core->run(); });
    return transport;
}

inline ChannelPtr LocalSocketTransport::open(const std::string_view link, ChannelHandlerPtr handler) {
    return core_->open(link, handler);
}

inline std::size_t LocalSocketTransport::step(const Duration elapsed) { return core_->step(elapsed); }

inline LocalSocketTransport::~LocalSocketTransport() {
    core_->stop();
    if (thread_.joinable()) {
        // Destroyed inside a handler's call, this is the thread: it cannot wait
        // for itself, and it ends once that call returns.
        if (thread_.get_id() == std::this_thread::get_id()) {
            thread_.detach();
        } else {
            thread_.join();
        }
    }
    core_->shutdown();
}

inline LocalSocketTransport::FileDescriptor&
LocalSocketTransport::FileDescriptor::operator=(FileDescriptor&& other) noexcept {
    if (this != &other) {
        reset();
        fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
}

inline void LocalSocketTransport::FileDescriptor::reset() noexcept {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
}

// ─────────────────────────────────────────────────────────────────────────────
// Core — making one
// ─────────────────────────────────────────────────────────────────────────────

inline LocalSocketTransport::Core::Core(const Role role, const std::string_view path,
                                        const LocalSocketOptions& options, const std::string_view call)
    : role_(role)
    , path_(path)
    , retry_(detail::requiredDuration(options.retryInterval, "retryInterval",
                                      "how often an end that is down tries again", call))
    , stall_(detail::requiredDuration(options.stallTimeout, "stallTimeout",
                                      "how long a peer may leave bytes waiting, or LocalSocketOptions::never", call))
    , maxMessage_(options.maxMessageBytes)
    , sendBuffer_(options.sendBufferBytes)
    , drive_(options.drive) {
    const std::string prefix = std::string("LocalSocketTransport::").append(call).append("('").append(path_)
                                   .append("'): ");
    if (maxMessage_ == 0 || maxMessage_ > std::numeric_limits<std::uint32_t>::max())
        throw std::invalid_argument(prefix + "LocalSocketOptions::maxMessageBytes must be from 1 to 4294967295");
    if (sendBuffer_ > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw std::invalid_argument(prefix + "LocalSocketOptions::sendBufferBytes does not fit SO_SNDBUF");
    if (path_.empty() || path_.find('\0') != std::string::npos)
        throw std::invalid_argument(prefix + "the path is empty or holds a NUL");
    if (path_.size() > maxPathBytes())
        throw std::invalid_argument(prefix + "the path is " + std::to_string(path_.size())
                                    + " bytes, and a socket's path is at most " + std::to_string(maxPathBytes())
                                    + " on this platform");
    if (drive_ == LocalSocketOptions::Drive::Thread) {
        std::array<int, 2> ends{-1, -1};
        if (::pipe(ends.data()) != 0) throw std::runtime_error(prefix + "cannot make a pipe: " + errorText(errno));
        wakeRead_ = FileDescriptor(ends[0]);
        wakeWrite_ = FileDescriptor(ends[1]);
        if (!dontBlock(ends[0]) || !dontBlock(ends[1]))
            throw std::runtime_error(prefix + "cannot make a pipe: " + errorText(errno));
    }
    if (role_ == Role::Listener) bindAndListen(call);
}

inline void LocalSocketTransport::Core::shutdown() noexcept {
    const std::lock_guard lock(mu_);
    for (End& end : ends_) end = End{};
    for (const std::unique_ptr<Connection>& c : connections_) {
        c->fd.reset();
        c->state = Connection::State::Free;
        c->end = npos;
    }
    listener_.reset();
    if (bound_) ::unlink(path_.c_str());
    bound_ = false;
    lock_.reset();
}

inline void LocalSocketTransport::Core::bindAndListen(const std::string_view call) {
    const std::string prefix = std::string("LocalSocketTransport::").append(call).append("('").append(path_)
                                   .append("'): ");
    const std::string lockPath = path_ + ".lock";
    lock_ = FileDescriptor(::open(lockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600));
    if (!lock_) throw std::runtime_error(prefix + "cannot open '" + lockPath + "': " + errorText(errno));
    if (::flock(lock_.get(), LOCK_EX | LOCK_NB) != 0) {
        const int error = errno;
        if (error == EWOULDBLOCK)
            throw std::runtime_error(prefix + "another listener holds '" + lockPath + "'");
        throw std::runtime_error(prefix + "cannot lock '" + lockPath + "': " + errorText(error));
    }
    // The lock is held, so a socket file at the path was left by a listener
    // that has gone.
    if (::unlink(path_.c_str()) != 0 && errno != ENOENT)
        throw std::runtime_error(prefix + "cannot remove the socket file a listener left: " + errorText(errno));
    listener_ = FileDescriptor(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!listener_ || !prepare(listener_.get()))
        throw std::runtime_error(prefix + "cannot make a socket: " + errorText(errno));
    const sockaddr_un where = address(path_);
    if (::bind(listener_.get(), reinterpret_cast<const sockaddr*>(&where), sizeof(where)) != 0)
        throw std::runtime_error(prefix + "cannot bind: " + errorText(errno));
    bound_ = true;
    if (::listen(listener_.get(), SOMAXCONN) != 0) {
        const int error = errno;
        ::unlink(path_.c_str());
        bound_ = false;
        throw std::runtime_error(prefix + "cannot listen: " + errorText(error));
    }
}

inline sockaddr_un LocalSocketTransport::Core::address(const std::string_view path) {
    sockaddr_un where{};
    where.sun_family = AF_UNIX;
    std::memcpy(where.sun_path, path.data(), std::min(path.size(), maxPathBytes()));
    return where;
}

inline std::string LocalSocketTransport::Core::errorText(const int error) {
    return std::generic_category().message(error);
}

inline void LocalSocketTransport::Core::putLe16(std::byte* out, const std::uint16_t value) noexcept {
    const unsigned wide = value;
    out[0] = static_cast<std::byte>(wide & 0xFFU);
    out[1] = static_cast<std::byte>((wide >> 8U) & 0xFFU);
}

inline void LocalSocketTransport::Core::putLe32(std::byte* out, const std::uint32_t value) noexcept {
    for (std::size_t i = 0; i < 4; ++i) out[i] = static_cast<std::byte>((value >> (8U * i)) & 0xFFU);
}

inline std::uint16_t LocalSocketTransport::Core::getLe16(const std::byte* in) noexcept {
    return static_cast<std::uint16_t>(std::to_integer<unsigned>(in[0]) | (std::to_integer<unsigned>(in[1]) << 8U));
}

inline std::uint32_t LocalSocketTransport::Core::getLe32(const std::byte* in) noexcept {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) value |= std::to_integer<std::uint32_t>(in[i]) << (8U * i);
    return value;
}

inline bool LocalSocketTransport::Core::hasMagic(const Connection& c) noexcept {
    const std::size_t have = std::min(c.inSize - c.inHead, detail::kLocalSocketMagic.size());
    return have == 0 || std::memcmp(c.in.data() + c.inHead, detail::kLocalSocketMagic.data(), have) == 0;
}

inline bool LocalSocketTransport::Core::dontBlock(const int fd) {
    const int flags = ::fcntl(fd, F_GETFL);
    if (flags < 0) return false;
    const unsigned nonBlocking = static_cast<unsigned>(flags) | static_cast<unsigned>(O_NONBLOCK);
    return ::fcntl(fd, F_SETFL, static_cast<int>(nonBlocking)) == 0 && ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0;
}

inline bool LocalSocketTransport::Core::prepare(const int fd) const {
    if (!dontBlock(fd)) return false;
#ifdef SO_NOSIGPIPE
    const int on = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0) return false;
#endif
    if (sendBuffer_ != 0) {
        const int bytes = static_cast<int>(sendBuffer_);
        if (::setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes)) != 0) return false;
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Core — what any thread may call
// ─────────────────────────────────────────────────────────────────────────────

inline ChannelPtr LocalSocketTransport::Core::open(const std::string_view link, const ChannelHandlerPtr& handler) {
    if (!handler)
        throw std::invalid_argument("LocalSocketTransport::open('" + std::string(link) + "'): null handler");
    if (link.size() > std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument("LocalSocketTransport::open: a link's name is at most 65535 bytes, and this one is "
                                    + std::to_string(link.size()));
    const std::lock_guard lock(mu_);
    std::size_t index = ends_.size();
    for (std::size_t i = 0; i < ends_.size(); ++i) {
        if (ends_[i].open && ends_[i].name == link)
            throw std::logic_error("LocalSocketTransport::open('" + std::string(link)
                                   + "'): this transport already has the link open");
        if (!ends_[i].open && index == ends_.size()) index = i;
    }
    // Everything that may throw comes before the channel exists: a channel that
    // is destroyed closes its end, which takes the lock held here.
    if (index == ends_.size()) ends_.emplace_back();
    std::string name(link);
    const std::uint64_t id = ++lastEndId_;
    auto channel = std::make_shared<Channel>(shared_from_this(), index, id);
    End& end = ends_[index];
    end.name = std::move(name);
    end.handler = handler;
    end.channel = channel;
    end.id = id;
    end.open = true;
    end.up = false;
    end.connection = npos;
    end.nextAttempt = now_;
    end.reason.clear();
    dirty_ = true;
    wake();
    return channel;
}

inline void LocalSocketTransport::Core::close(const std::size_t end, const std::uint64_t id) noexcept {
    const std::lock_guard lock(mu_);
    if (end < ends_.size() && ends_[end].open && ends_[end].id == id) {
        shutEnd(end);
        wake();
    }
}

inline bool LocalSocketTransport::Core::send(const std::size_t end, const std::uint64_t id, const ByteSpan message) {
    const std::lock_guard lock(mu_);
    if (end >= ends_.size() || !ends_[end].open || ends_[end].id != id) return false;
    const End& from = ends_[end];
    if (message.size() > maxMessage_)
        throw std::length_error("LocalSocketTransport: a message of " + std::to_string(message.size())
                                + " bytes for link '" + from.name + "' is over LocalSocketOptions::maxMessageBytes, "
                                + std::to_string(maxMessage_));
    if (!from.up || from.connection == npos) return false;
    Connection& c = *connections_[from.connection];
    if (c.state != Connection::State::Joined || c.closing) return false;
    if (c.outHead != c.out.size()) {
        c.refused = true;   // the pass that writes the rest tells the end of room
        return false;
    }
    std::array<std::byte, kPrefixBytes> prefix{};
    putLe32(prefix.data(), static_cast<std::uint32_t>(message.size()));
    std::array<iovec, 2> parts{};
    parts[0].iov_base = prefix.data();
    parts[0].iov_len = prefix.size();
    // iovec has one type for reading and for writing, and sendmsg() only reads.
    parts[1].iov_base = const_cast<std::byte*>(message.data());
    parts[1].iov_len = message.size();
    msghdr header{};
    header.msg_iov = parts.data();
    header.msg_iovlen = 2;
    ssize_t taken = 0;
    do {
        taken = ::sendmsg(c.fd.get(), &header, detail::kLocalSocketSendFlags);
    } while (taken < 0 && errno == EINTR);
    if (taken < 0) {
        if (detail::wouldBlock(errno)) {
            c.refused = true;
        } else {
            // The peer has gone: the pass closes the connection and tells the end.
            c.closing = true;
            dirty_ = true;
        }
        wake();
        return false;
    }
    const auto sent = static_cast<std::size_t>(taken);
    if (sent == prefix.size() + message.size()) return true;
    // The socket took a part. The rest waits here, and the message is taken.
    c.out.clear();
    c.outHead = 0;
    if (sent < prefix.size()) {
        c.out.insert(c.out.end(), prefix.begin() + static_cast<std::ptrdiff_t>(sent), prefix.end());
        c.out.insert(c.out.end(), message.begin(), message.end());
    } else {
        c.out.insert(c.out.end(), message.begin() + static_cast<std::ptrdiff_t>(sent - prefix.size()), message.end());
    }
    wake();
    return true;
}

inline std::size_t LocalSocketTransport::Core::step(const Duration elapsed) {
    if (elapsed < Duration::zero())
        throw std::invalid_argument("LocalSocketTransport::step: time does not go back");
    if (drive_ == LocalSocketOptions::Drive::Thread)
        throw std::logic_error("LocalSocketTransport::step: this transport has a thread of its own (Drive::Thread)");
    std::unique_lock lock(mu_);
    if (stepping_) return 0;
    now_ += elapsed;
    stepping_ = true;
    // Destroyed before `lock`, so with the lock held, also when a handler threw.
    struct Done {
        bool& stepping;
        ~Done() { stepping = false; }
    } const done{stepping_};
    calls_ = 0;
    passes(lock);
    return calls_;
}

inline void LocalSocketTransport::Core::passes(std::unique_lock<std::mutex>& lock) {
    do {
        dirty_ = false;
        pass(lock);
    } while (dirty_ && !stop_);
}

inline void LocalSocketTransport::Core::wake() noexcept {
    if (drive_ != LocalSocketOptions::Drive::Thread || woken_) return;
    const std::byte one{1};
    woken_ = ::write(wakeWrite_.get(), &one, 1) == 1;
}

inline void LocalSocketTransport::Core::stop() noexcept {
    const std::lock_guard lock(mu_);
    stop_ = true;
    wake();
}

inline void LocalSocketTransport::Core::run() {
    std::unique_lock lock(mu_);
    auto last = std::chrono::steady_clock::now();
    while (!stop_) {
        const auto present = std::chrono::steady_clock::now();
        now_ += std::chrono::duration_cast<Duration>(present - last);
        last = present;
        passes(lock);
        if (stop_) break;
        const int wait = fillPollSet();
        // Outside the lock: a send(), an open() or a close() on another thread
        // writes to the pipe and this returns.
        lock.unlock();
        const int ready = ::poll(pollSet_.data(), static_cast<nfds_t>(pollSet_.size()), wait);
        lock.lock();
        // What poll() found to read is what the next pass reads. A descriptor
        // with any event at all counts: a closed or broken one is found by
        // reading it.
        for (std::size_t i = 1; ready > 0 && i < pollSet_.size(); ++i) {
            if (pollSet_[i].revents == 0) continue;
            if (pollOwner_[i] == npos) {
                acceptable_ = true;
            } else if (pollOwner_[i] < connections_.size()) {
                connections_[pollOwner_[i]]->readable = true;
            }
        }
        std::array<std::byte, 16> drained{};
        while (::read(wakeRead_.get(), drained.data(), drained.size()) > 0) {
        }
        woken_ = false;
    }
}

inline int LocalSocketTransport::Core::fillPollSet() {
    const auto events = [](const bool alsoRoom) {
        const unsigned wanted = static_cast<unsigned>(POLLIN) | (alsoRoom ? static_cast<unsigned>(POLLOUT) : 0U);
        return static_cast<short>(wanted);
    };
    Duration due = Duration::max();
    pollSet_.clear();
    pollOwner_.clear();
    pollSet_.push_back(pollfd{wakeRead_.get(), events(false), 0});
    pollOwner_.push_back(npos);
    if (listener_) {
        if (now_ >= acceptAfter_) {
            pollSet_.push_back(pollfd{listener_.get(), events(false), 0});
            pollOwner_.push_back(npos);
        } else {
            acceptable_ = true;   // to be tried when the wait is over
            due = std::min(due, acceptAfter_);
        }
    }
    const bool stalls = stall_ != LocalSocketOptions::never;
    for (std::size_t i = 0; i < connections_.size(); ++i) {
        const Connection& c = *connections_[i];
        if (c.state == Connection::State::Free) continue;
        pollSet_.push_back(pollfd{c.fd.get(), events(c.refused || c.outHead != c.out.size()), 0});
        pollOwner_.push_back(i);
        const bool timed = c.state == Connection::State::Joined ? c.timing : role_ == Role::Listener;
        if (stalls && timed) due = std::min(due, c.since + stall_);
    }
    if (role_ == Role::Connector)
        for (const End& end : ends_)
            if (end.open && end.connection == npos) due = std::min(due, end.nextAttempt);
    if (due == Duration::max()) return -1;
    if (due <= now_) return 0;
    // Rounded up: a wait that ends a fraction early would find nothing due.
    const auto millis = std::chrono::ceil<std::chrono::milliseconds>(due - now_).count();
    return static_cast<int>(std::min<std::chrono::milliseconds::rep>(millis, std::numeric_limits<int>::max()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Core — the pass
// ─────────────────────────────────────────────────────────────────────────────

inline void LocalSocketTransport::Core::pass(std::unique_lock<std::mutex>& lock) {
    sweep();
    for (std::size_t i = 0; i < connections_.size(); ++i)
        if (connections_[i]->state != Connection::State::Free && connections_[i]->closing)
            drop(lock, i);
    // Joined connections first: one that has closed frees its end for a
    // connection that is waiting to take it.
    for (std::size_t i = 0; i < connections_.size(); ++i)
        if (connections_[i]->state == Connection::State::Joined) serviceJoined(lock, i);
    if (role_ == Role::Listener) {
        acceptAll();
    } else {
        connectDue(lock);
    }
    for (std::size_t i = 0; i < connections_.size(); ++i)
        if (connections_[i]->state == Connection::State::Preamble) servicePreamble(lock, i);
}

inline void LocalSocketTransport::Core::sweep() {
    for (std::size_t i = 0; i < ends_.size(); ++i)
        if (ends_[i].open && (ends_[i].handler.expired() || ends_[i].channel.expired())) shutEnd(i);
}

inline void LocalSocketTransport::Core::shutEnd(const std::size_t end) noexcept {
    End& leaving = ends_[end];
    if (leaving.connection != npos) {
        Connection& c = *connections_[leaving.connection];
        c.closing = true;
        c.end = npos;
    }
    leaving = End{};
    dirty_ = true;
}

inline void LocalSocketTransport::Core::drop(std::unique_lock<std::mutex>& lock, const std::size_t connection) {
    Connection& c = *connections_[connection];
    const std::size_t end = c.end;
    const std::uint64_t id = c.endId;
    c.fd.reset();
    c.state = Connection::State::Free;
    c.closing = false;
    c.end = npos;
    c.inHead = 0;
    c.inSize = 0;
    c.out.clear();
    c.outHead = 0;
    c.refused = false;
    c.timing = false;
    c.readable = true;
    if (end == npos || !ends_[end].open || ends_[end].id != id) return;
    End& owner = ends_[end];
    owner.connection = npos;
    owner.nextAttempt = now_ + retry_;
    tell(lock, end, id, Tell::Down);
}

inline std::size_t LocalSocketTransport::Core::freeConnection() {
    for (std::size_t i = 0; i < connections_.size(); ++i)
        if (connections_[i]->state == Connection::State::Free) return i;
    connections_.push_back(std::make_unique<Connection>());
    return connections_.size() - 1;
}

inline void LocalSocketTransport::Core::acceptAll() {
    if (now_ < acceptAfter_ || !listener_ || !acceptable_) return;
    for (;;) {
        FileDescriptor fd(::accept(listener_.get(), nullptr, nullptr));
        if (!fd) {
            const int error = errno;
            if (error == EINTR || error == ECONNABORTED) continue;
            if (detail::wouldBlock(error)) {   // nobody is waiting
                if (drive_ == LocalSocketOptions::Drive::Thread) acceptable_ = false;
                return;
            }
            // Out of descriptors, most likely. Whoever is waiting stays in the
            // queue, and the listener looks again after the interval.
            noteStranger("the listener at '" + path_ + "' cannot accept a connection: " + errorText(error));
            acceptAfter_ = now_ + retry_;
            return;
        }
        if (!prepare(fd.get())) continue;
        Connection& c = *connections_[freeConnection()];
        c.fd = std::move(fd);
        c.state = Connection::State::Preamble;
        c.since = now_;
    }
}

inline void LocalSocketTransport::Core::connectDue(std::unique_lock<std::mutex>& lock) {
    for (std::size_t i = 0; i < ends_.size(); ++i) {
        End& end = ends_[i];
        if (!end.open || end.connection != npos || end.nextAttempt > now_) continue;
        end.nextAttempt = now_ + retry_;
        FileDescriptor fd(::socket(AF_UNIX, SOCK_STREAM, 0));
        if (!fd || !prepare(fd.get())) {
            note(end, spdlog::level::warn, "cannot make a socket: " + errorText(errno));
            continue;
        }
        const sockaddr_un where = address(path_);
        if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&where), sizeof(where)) != 0) {
            // No listener yet, or one whose queue is full: both pass.
            note(end, spdlog::level::info, "cannot connect to '" + path_ + "': " + errorText(errno));
            continue;
        }
        const std::size_t place = freeConnection();
        Connection& c = *connections_[place];
        c.fd = std::move(fd);
        c.state = Connection::State::Preamble;
        c.end = i;
        c.endId = end.id;
        c.since = now_;
        end.connection = place;
        c.out.resize(kAskBytes + end.name.size());
        std::memcpy(c.out.data(), detail::kLocalSocketMagic.data(), detail::kLocalSocketMagic.size());
        putLe16(c.out.data() + 4, kVersion);
        putLe16(c.out.data() + 6, static_cast<std::uint16_t>(end.name.size()));
        std::memcpy(c.out.data() + kAskBytes, end.name.data(), end.name.size());
        c.outHead = 0;
        if (!flush(c)) drop(lock, place);
    }
}

inline LocalSocketTransport::Core::Read LocalSocketTransport::Core::receive(Connection& c, const std::size_t want) {
    if (!c.readable) return Read::Blocked;
    // The thread learns of what arrives from poll(), so a socket found empty
    // costs it no recv() until poll() says otherwise. A caller that steps has no
    // poll(), and asks the socket every time.
    const bool polled = drive_ == LocalSocketOptions::Drive::Thread;
    if (c.inHead != 0) {
        std::memmove(c.in.data(), c.in.data() + c.inHead, c.inSize - c.inHead);
        c.inSize -= c.inHead;
        c.inHead = 0;
    }
    const std::size_t room = std::max(want, kFirstBufferBytes);
    if (c.in.size() < room) c.in.resize(room);
    for (;;) {
        const std::size_t offered = c.in.size() - c.inSize;
        const ssize_t got = ::recv(c.fd.get(), c.in.data() + c.inSize, offered, 0);
        if (got > 0) {
            c.inSize += static_cast<std::size_t>(got);
            // A stream socket fills what it is offered from what has arrived,
            // so less than that is all there was: no recv() is spent on finding
            // the socket empty.
            if (static_cast<std::size_t>(got) == offered) return Read::More;
            if (polled) c.readable = false;
            return Read::Drained;
        }
        if (got == 0) return Read::Closed;
        if (errno == EINTR) continue;
        if (!detail::wouldBlock(errno)) return Read::Closed;
        if (polled) c.readable = false;
        return Read::Blocked;
    }
}

inline bool LocalSocketTransport::Core::flush(Connection& c) {
    while (c.outHead != c.out.size()) {
        const ssize_t taken =
            ::send(c.fd.get(), c.out.data() + c.outHead, c.out.size() - c.outHead, detail::kLocalSocketSendFlags);
        if (taken > 0) {
            c.outHead += static_cast<std::size_t>(taken);
            c.timing = false;   // the peer is reading: a stall is counted from here
            continue;
        }
        if (taken < 0 && errno == EINTR) continue;
        if (taken < 0 && detail::wouldBlock(errno)) return true;
        return false;
    }
    c.out.clear();
    c.outHead = 0;
    return true;
}

inline void LocalSocketTransport::Core::answer(Connection& c, const Verdict verdict) {
    std::array<std::byte, kAnswerBytes> bytes{};
    std::memcpy(bytes.data(), detail::kLocalSocketMagic.data(), detail::kLocalSocketMagic.size());
    putLe16(bytes.data() + 4, kVersion);
    bytes[6] = static_cast<std::byte>(verdict);
    c.out.insert(c.out.end(), bytes.begin(), bytes.end());
    if (!flush(c)) {
        c.closing = true;
        dirty_ = true;
    }
}

inline void LocalSocketTransport::Core::servicePreamble(std::unique_lock<std::mutex>& lock,
                                                        const std::size_t connection) {
    Connection& c = *connections_[connection];
    if (c.closing) return;   // the next pass closes it
    if (!flush(c)) {
        drop(lock, connection);
        return;
    }
    if (role_ == Role::Listener) {
        readAsk(lock, connection);
    } else {
        readAnswer(lock, connection);
    }
}

inline void LocalSocketTransport::Core::readAsk(std::unique_lock<std::mutex>& lock, const std::size_t connection) {
    Connection& c = *connections_[connection];
    bool askedTheHolder = false;
    for (;;) {
        if (!hasMagic(c)) {
            noteStranger("a peer at '" + path_ + "' sent bytes that are not this transport's, and was closed");
            drop(lock, connection);
            return;
        }
        const std::size_t have = c.inSize - c.inHead;
        std::size_t want = kAskBytes;
        if (have >= kAskBytes) {
            const std::byte* ask = c.in.data() + c.inHead;
            const std::uint16_t version = getLe16(ask + 4);
            const std::size_t nameBytes = getLe16(ask + 6);
            if (version != kVersion) {
                answer(c, Verdict::Version);
                noteStranger("a peer at '" + path_ + "' speaks transport version " + std::to_string(version)
                             + ", this end speaks " + std::to_string(kVersion) + ", and the peer was closed");
                drop(lock, connection);
                return;
            }
            want = kAskBytes + nameBytes;
            if (have >= want) {
                const std::string_view name(reinterpret_cast<const char*>(ask + kAskBytes), nameBytes);
                std::size_t found = npos;
                for (std::size_t i = 0; i < ends_.size() && found == npos; ++i)
                    if (ends_[i].open && ends_[i].name == name) found = i;
                if (found == npos) {
                    spdlog::debug("dag::remote: a peer at '{}' asked for link '{}', which no end has opened here",
                                  path_, name);
                    answer(c, Verdict::NoSuchLink);
                    drop(lock, connection);
                    return;
                }
                if (ends_[found].connection != npos && !askedTheHolder) {
                    // The peer that holds the link may be this one, gone and come
                    // back: its old connection says so once everything on it has
                    // been read. Handlers are called meanwhile, so start again
                    // from what this connection asked.
                    askedTheHolder = true;
                    connections_[ends_[found].connection]->readable = true;
                    serviceJoined(lock, ends_[found].connection, true);
                    if (c.state != Connection::State::Preamble || c.closing) return;
                    continue;
                }
                End& end = ends_[found];
                if (end.connection != npos) {
                    answer(c, Verdict::Busy);
                    note(end, spdlog::level::warn, "a second peer asked for the link, and was turned away");
                    drop(lock, connection);
                    return;
                }
                c.inHead += want;
                c.state = Connection::State::Joined;
                c.end = found;
                c.endId = end.id;
                c.timing = false;
                end.connection = connection;
                end.reason.clear();
                answer(c, Verdict::Joined);
                tell(lock, found, c.endId, Tell::Up);
                if (c.state == Connection::State::Joined && !c.closing) serviceJoined(lock, connection);
                return;
            }
        }
        const Read read = receive(c, want);
        if (read == Read::Closed) {
            drop(lock, connection);
            return;
        }
        if (read == Read::Blocked) break;
    }
    if (stall_ != LocalSocketOptions::never && now_ - c.since >= stall_) {
        noteStranger("a peer at '" + path_ + "' did not name its link within stallTimeout, and was closed");
        drop(lock, connection);
    }
}

inline void LocalSocketTransport::Core::readAnswer(std::unique_lock<std::mutex>& lock,
                                                   const std::size_t connection) {
    Connection& c = *connections_[connection];
    End& end = ends_[c.end];
    for (;;) {
        if (!hasMagic(c)) {
            note(end, spdlog::level::warn, "what listens at '" + path_ + "' is not this transport");
            drop(lock, connection);
            return;
        }
        if (c.inSize - c.inHead >= kAnswerBytes) {
            const std::byte* said = c.in.data() + c.inHead;
            const std::uint16_t version = getLe16(said + 4);
            const auto verdict = std::to_integer<std::uint8_t>(said[6]);
            if (version != kVersion) {
                note(end, spdlog::level::warn,
                     "the listener at '" + path_ + "' speaks transport version " + std::to_string(version)
                         + ", and this end speaks " + std::to_string(kVersion));
            } else if (verdict == static_cast<std::uint8_t>(Verdict::Version)) {
                note(end, spdlog::level::warn,
                     "the listener at '" + path_ + "' does not speak transport version " + std::to_string(kVersion));
            } else if (verdict == static_cast<std::uint8_t>(Verdict::Joined)) {
                c.inHead += kAnswerBytes;
                c.state = Connection::State::Joined;
                c.timing = false;
                end.reason.clear();
                const std::size_t index = c.end;
                tell(lock, index, c.endId, Tell::Up);
                if (c.state == Connection::State::Joined && !c.closing) serviceJoined(lock, connection);
                return;
            } else if (verdict == static_cast<std::uint8_t>(Verdict::NoSuchLink)) {
                note(end, spdlog::level::warn, "the listener at '" + path_ + "' has no end open for this link");
            } else if (verdict == static_cast<std::uint8_t>(Verdict::Busy)) {
                note(end, spdlog::level::warn, "the listener at '" + path_ + "' already has a peer on this link");
            } else {
                note(end, spdlog::level::warn,
                     "the listener at '" + path_ + "' answered " + std::to_string(verdict) + ", which is no answer");
            }
            drop(lock, connection);
            return;
        }
        const Read read = receive(c, kAnswerBytes);
        if (read == Read::Closed) {
            note(end, spdlog::level::warn, "the listener at '" + path_ + "' closed the connection without an answer");
            drop(lock, connection);
            return;
        }
        if (read == Read::Blocked) return;
    }
}

inline void LocalSocketTransport::Core::serviceJoined(std::unique_lock<std::mutex>& lock,
                                                      const std::size_t connection, const bool toTheEnd) {
    // The connection is this thread's to close and its `in` this thread's to
    // read, so `c` holds across a handler's call; what another thread may change
    // meanwhile is `closing`, and what a handler may is that and no more.
    Connection& c = *connections_[connection];
    const auto live = [&c] { return c.state == Connection::State::Joined && !c.closing; };
    if (!live()) return;
    if (!flush(c)) {
        drop(lock, connection);
        return;
    }
    if (c.refused && c.outHead == c.out.size()) {
        pollfd room{c.fd.get(), POLLOUT, 0};
        if (::poll(&room, 1, 0) > 0 && (static_cast<unsigned>(room.revents) & static_cast<unsigned>(POLLOUT)) != 0) {
            c.refused = false;
            c.timing = false;
            tell(lock, c.end, c.endId, Tell::Writable);
            if (!live()) return;
        }
    }
    if (!c.refused && c.outHead == c.out.size()) {
        c.timing = false;
    } else if (!c.timing) {
        c.timing = true;
        c.since = now_;
    } else if (stall_ != LocalSocketOptions::never && now_ - c.since >= stall_) {
        if (c.end != npos)
            spdlog::warn("dag::remote: link '{}': the peer at '{}' took no bytes for stallTimeout, and was closed",
                         ends_[c.end].name, path_);
        drop(lock, connection);
        return;
    }
    for (bool drained = false;;) {
        std::size_t want = kPrefixBytes;
        while (c.inSize - c.inHead >= kPrefixBytes) {
            const std::size_t length = getLe32(c.in.data() + c.inHead);
            if (length > maxMessage_) {
                if (c.end != npos)
                    spdlog::warn("dag::remote: link '{}': the peer at '{}' announced a message of {} bytes, over "
                                 "LocalSocketOptions::maxMessageBytes, {}, and was closed",
                                 ends_[c.end].name, path_, length, maxMessage_);
                drop(lock, connection);
                return;
            }
            want = kPrefixBytes + length;
            if (c.inSize - c.inHead < want) break;
            const ByteSpan message(c.in.data() + c.inHead + kPrefixBytes, length);
            c.inHead += want;
            want = kPrefixBytes;
            tell(lock, c.end, c.endId, Tell::Message, message);
            if (!live()) return;
        }
        if (drained) return;
        const Read read = receive(c, want);
        if (read == Read::Closed) {
            drop(lock, connection);
            return;
        }
        if (read == Read::Blocked) return;
        drained = read == Read::Drained && !toTheEnd;
    }
}

inline bool LocalSocketTransport::Core::tell(std::unique_lock<std::mutex>& lock, const std::size_t end,
                                             const std::uint64_t id, const Tell what, const ByteSpan message) {
    if (end == npos || !ends_[end].open || ends_[end].id != id) return false;
    End& to = ends_[end];
    // Up and Down are told in pairs, and nothing is told to an end that is down.
    if (to.up == (what == Tell::Up)) return false;
    ChannelHandlerPtr handler = to.handler.lock();
    std::shared_ptr<Channel> channel = to.channel.lock();
    if (!handler || !channel) return false;   // an end that closed: the next sweep finds it
    if (what == Tell::Up) to.up = true;
    if (what == Tell::Down) to.up = false;
    ++calls_;
    // Called, and let go of, outside the lock: a handler may send, close and
    // open, and the last reference to one may be this one.
    lock.unlock();
    try {
        switch (what) {
            case Tell::Up:       handler->onUp(*channel); break;
            case Tell::Message:  handler->onMessage(*channel, message); break;
            case Tell::Writable: handler->onWritable(*channel); break;
            case Tell::Down:     handler->onDown(); break;
        }
    } catch (...) {
        handler.reset();
        channel.reset();
        lock.lock();
        if (drive_ == LocalSocketOptions::Drive::Caller) throw;
        failed(end, id, std::current_exception());
        return true;
    }
    handler.reset();
    channel.reset();
    lock.lock();
    return true;
}

inline void LocalSocketTransport::Core::failed(const std::size_t end, const std::uint64_t id,
                                               const std::exception_ptr& thrown) {
    std::string what = "something that is no std::exception";
    try {
        std::rethrow_exception(thrown);
    } catch (const std::exception& e) {
        what = e.what();
    } catch (...) {   // NOLINT(bugprone-empty-catch): `what` already says so
    }
    if (end >= ends_.size() || !ends_[end].open || ends_[end].id != id) {
        spdlog::error("dag::remote: a handler threw on the transport's thread: {}", what);
        return;
    }
    End& owner = ends_[end];
    spdlog::error("dag::remote: link '{}': its handler threw on the transport's thread, and its connection is "
                  "closed and tried again: {}",
                  owner.name, what);
    if (owner.connection != npos) {
        connections_[owner.connection]->closing = true;
        dirty_ = true;
    }
}

inline void LocalSocketTransport::Core::note(End& end, const spdlog::level::level_enum level,
                                             std::string reason) const {
    if (end.reason == reason) return;
    spdlog::log(level, "dag::remote: link '{}': {}", end.name, reason);
    end.reason = std::move(reason);
}

inline void LocalSocketTransport::Core::noteStranger(std::string reason) {
    if (stranger_ == reason) return;
    spdlog::warn("dag::remote: {}", reason);
    stranger_ = std::move(reason);
}

} // namespace dag::remote
