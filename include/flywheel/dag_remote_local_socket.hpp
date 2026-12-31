// =============================================================================
// flywheel-dag — A header-only C++23 reactive DAG computation engine
//
// Copyright (c) 2026 Rob Tomlin
//
// Licensed under the MIT License. See LICENSE file in the project root for
// full license information.
// =============================================================================

#pragma once
// dag_remote_local_socket.hpp — a transport between processes on one host
//
// LocalSocketTransport keeps the contract of dag_remote_transport.hpp over a
// Unix domain stream socket. dag_remote.hpp does not include this header: a
// program that wants the transport includes it. It needs POSIX sockets, and
// where <sys/un.h> does not exist (Windows) it declares nothing and still
// compiles. FLYWHEEL_DAG_HAS_LOCAL_SOCKET is defined where the transport exists.
//
// Sockets and links
// ─────────────────
// A transport is one end of one path: the listener, of which a path has one, or
// a connector, of which it has any number. A connector makes one connection for
// each link it opens and names the link on it, and the listener hands the
// connection to the end that opened that name. So each link has a kernel buffer
// of its own: a peer that is slow on one link holds up no other.
//
//     auto controller = LocalSocketTransport::listen("/run/app/links.sock", options);
//     auto worker     = LocalSocketTransport::connect("/run/app/links.sock", options);
//
// Either may start first. A connector's end connects when it is opened, and
// from then on an end that is down tries again every retryInterval, whatever
// took it down: no listener to reach, a listener that turned it away, or a
// connection that was lost.
//
// What is turned away, and what the ends read
// ────────────────────────────────────────────
//   a name no end has opened on the listener   both ends stay down
//   a name that is already joined              the first pair stays joined, and
//                                              the newcomer stays down
//   bytes that are not this transport's, or    the connection is closed, and a
//   another version of it                      connector stays down
//
// A transport says up or down and nothing else, so each of these reads as a link
// with no peer. The reason is logged at `warn`, once until it changes. Two ends
// this transport joins whose links speak different protocol versions are the
// links' to refuse (dag_remote.hpp).
//
// The path
// ────────
// The listener holds flock() on "<path>.lock" while it lives, which is what makes
// the path its own: a second listener throws, and a socket file left at the path
// by a process that has gone is replaced. The listener removes its socket file
// when it is destroyed and leaves the lock file, since removing that would race
// with the next listener. Whoever may open the path may attach: the permissions
// of its directory are the application's to set.
//
// Messages, room and a peer that stops reading
// ─────────────────────────────────────────────
// A message crosses as its length and its bytes. A length over maxMessageBytes
// closes the connection before the message is read, so a corrupt length cannot
// ask for the host's memory; a send() of a message over it throws
// std::length_error, since it could never be taken.
//
// send() writes to the socket on the caller's thread and never blocks. When the
// socket takes a part of a message the transport keeps the rest, the answer is
// true, and every send() is false until the rest has gone. When a peer has left
// bytes waiting for stallTimeout the connection is closed and tried again: a
// peer that is stopped or hung keeps its socket open, and the kernel never says.
//
// Driving it
// ──────────
// A transport does its work in passes: it accepts and connects, reads what has
// arrived and tells the handlers, writes what was waiting, and closes what has
// closed or stalled. Handlers are called from a pass and from nowhere else, so
// from one thread at a time.
//
//   Drive::Thread  a thread of the transport's own makes a pass whenever a
//                  socket has something, an end was opened or closed, a send()
//                  was refused, or a retry or a stall is due. It measures time
//                  with std::chrono::steady_clock. An exception from a handler
//                  has nobody to go to: it is logged at `error`, and the end's
//                  connection is closed and tried again.
//   Drive::Caller  no thread. step(elapsed) is one pass and the transport's only
//                  clock: retryInterval and stallTimeout are measured in the
//                  time step() has been handed. An exception from a handler
//                  leaves through step(), and the call it was thrown from counts
//                  as made.
//
// Every effect of one end's call on a local socket is visible to the other end's
// next call, so two transports stepped in turn from one thread need no wait,
// which is how a test drives two engines:
//
//     a.step(); ta->step(); tb->step(); b.step();
//
// A handler that is destroyed while its channel lives is an end that closed, as
// the contract says, and is found at the next pass.
//
// A transport may be destroyed from any thread, its own included (the last
// reference let go inside a handler's call).
//
// A connection keeps one buffer for what it reads and one for what waits to be
// written, each grown to the largest message it has carried: nothing allocates
// once warm.

#include "dag_remote_transport.hpp"
#include "dag_remote_wire.hpp"

#if __has_include(<sys/un.h>) && __has_include(<sys/socket.h>) && __has_include(<sys/file.h>) && __has_include(<poll.h>)
#define FLYWHEEL_DAG_HAS_LOCAL_SOCKET 1

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

namespace dag::remote {

struct LocalSocketOptions {
    using Duration = std::chrono::nanoseconds;

    /// A stallTimeout that never closes a connection.
    static constexpr Duration never = Duration::max();

    /// How often an end that is down tries again. Required: listen() and
    /// connect() throw while it is unset.
    std::optional<Duration> retryInterval;

    /// How long bytes may wait for a peer to take them before the connection is
    /// closed and tried again, and how long a listener waits for a connection to
    /// say which link it is. Required; `never` is a value.
    std::optional<Duration> stallTimeout;

    /// The longest message that may cross. At most 2^32 − 1.
    std::size_t maxMessageBytes = std::size_t{16} << 20U;

    /// SO_SNDBUF for each connection; 0 leaves the system's.
    std::size_t sendBufferBytes = 0;

    /// Who makes the transport's passes: see "Driving it".
    enum class Drive : std::uint8_t { Thread, Caller };
    Drive drive = Drive::Thread;
};

class LocalSocketTransport final : public ITransport {
public:
    using Duration = LocalSocketOptions::Duration;

    /// The one listener of `path`. Throws std::invalid_argument for an option
    /// that is unset or out of range and for a path longer than maxPathBytes(),
    /// and std::runtime_error when another listener holds the path or the
    /// socket cannot be made.
    static std::shared_ptr<LocalSocketTransport> listen(std::string_view path, const LocalSocketOptions& options);

    /// A connector to the listener of `path`, which need not exist yet. Throws
    /// std::invalid_argument as listen() does.
    static std::shared_ptr<LocalSocketTransport> connect(std::string_view path, const LocalSocketOptions& options);

    /// Throws std::invalid_argument for a null handler and for a name over 65535
    /// bytes, and std::logic_error when this transport already has `link` open.
    ChannelPtr open(std::string_view link, ChannelHandlerPtr handler) override;

    /// For Drive::Caller: advance the transport's time by `elapsed` and make a
    /// pass. Returns the calls made to handlers; 0 from inside a step(). Throws
    /// std::invalid_argument for a negative `elapsed`, and std::logic_error on a
    /// transport with a thread of its own.
    std::size_t step(Duration elapsed = Duration::zero());

    /// The longest path a socket may have on this platform.
    static std::size_t maxPathBytes() noexcept { return sizeof(sockaddr_un{}.sun_path) - 1; }

    /// Ends the transport's thread, and closes every connection and a
    /// listener's socket and its hold on the path. The ends are told nothing
    /// more, and their channels refuse every send().
    ~LocalSocketTransport() override;
    LocalSocketTransport(const LocalSocketTransport&) = delete;
    LocalSocketTransport& operator=(const LocalSocketTransport&) = delete;
    LocalSocketTransport(LocalSocketTransport&&) = delete;
    LocalSocketTransport& operator=(LocalSocketTransport&&) = delete;

private:
    /// A descriptor that is closed with its owner.
    class FileDescriptor {
    public:
        FileDescriptor() noexcept = default;
        explicit FileDescriptor(const int fd) noexcept : fd_(fd) {}
        ~FileDescriptor() { reset(); }
        FileDescriptor(const FileDescriptor&) = delete;
        FileDescriptor& operator=(const FileDescriptor&) = delete;
        FileDescriptor(FileDescriptor&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
        FileDescriptor& operator=(FileDescriptor&& other) noexcept;

        int get() const noexcept { return fd_; }
        explicit operator bool() const noexcept { return fd_ >= 0; }
        void reset() noexcept;

    private:
        int fd_ = -1;
    };

    /// Everything the transport holds. A channel shares it, so a channel that
    /// outlives its transport still has something to refuse a send().
    class Core final : public std::enable_shared_from_this<Core> {
    public:
        enum class Role : std::uint8_t { Listener, Connector };

        /// Binds and listens, for a listener.
        Core(Role role, std::string_view path, const LocalSocketOptions& options, std::string_view call);
        ~Core() { shutdown(); }
        Core(const Core&) = delete;
        Core& operator=(const Core&) = delete;
        Core(Core&&) = delete;
        Core& operator=(Core&&) = delete;

        ChannelPtr open(std::string_view link, const ChannelHandlerPtr& handler);
        std::size_t step(Duration elapsed);
        bool send(std::size_t end, std::uint64_t id, ByteSpan message);
        void close(std::size_t end, std::uint64_t id) noexcept;

        /// The transport has gone: every socket is closed and every end with it.
        void shutdown() noexcept;

        /// What the transport's thread runs, until stop().
        void run();
        void stop() noexcept;

    private:
        static constexpr std::size_t npos = std::numeric_limits<std::size_t>::max();

        class Channel final : public IChannel {
        public:
            Channel(std::shared_ptr<Core> core, const std::size_t end, const std::uint64_t id)
                : core_(std::move(core)), end_(end), id_(id) {}
            ~Channel() override { core_->close(end_, id_); }
            Channel(const Channel&) = delete;
            Channel& operator=(const Channel&) = delete;
            Channel(Channel&&) = delete;
            Channel& operator=(Channel&&) = delete;

            bool send(const ByteSpan message) override { return core_->send(end_, id_, message); }
            void close() override { core_->close(end_, id_); }

        private:
            std::shared_ptr<Core> core_;
            std::size_t end_;
            std::uint64_t id_;   // tells this channel from a later one that took the same place
        };

        /// One link this transport has open.
        struct End {
            std::string name;
            std::weak_ptr<IChannelHandler> handler;
            std::weak_ptr<Channel> channel;
            std::uint64_t id = 0;
            bool open = false;
            bool up = false;                  // told onUp, and not onDown since
            std::size_t connection = npos;    // its place in connections_, once it has one
            Duration nextAttempt{0};          // a connector's: when to connect
            std::string reason;               // why it is down, as last logged
        };

        struct Connection {
            enum class State : std::uint8_t {
                Free,       // no socket: the place and its buffers wait for the next
                Preamble,   // a listener's: the link's name has not all arrived;
                            // a connector's: the listener has not answered
                Joined,     // carries a link's messages
            };

            FileDescriptor fd;
            State state = State::Free;
            bool closing = false;         // to be closed by the next pass
            std::size_t end = npos;       // the end it serves, while that end is open
            std::uint64_t endId = 0;
            Bytes in;                     // in[inHead, inSize) has arrived and is not yet read
            std::size_t inHead = 0;
            std::size_t inSize = 0;
            Bytes out;                    // out[outHead, size) was taken by a send() and is not yet written
            std::size_t outHead = 0;
            bool refused = false;         // a send() was refused for want of room
            bool readable = true;         // worth a recv(): false only on the thread, between two poll()s
            bool timing = false;          // `since` is running
            Duration since{0};            // Preamble: when accepted. Joined: when bytes began to wait
        };

        enum class Tell : std::uint8_t { Up, Message, Writable, Down };

        /// What a recv() found: bytes and maybe more behind them, bytes that
        /// left the socket empty, nothing yet, or a peer that has gone.
        enum class Read : std::uint8_t { More, Drained, Blocked, Closed };

        /// What a listener answers a connector's preamble with.
        enum class Verdict : std::uint8_t { Joined = 1, NoSuchLink = 2, Busy = 3, Version = 4 };

        static constexpr std::uint16_t kVersion = 1;
        static constexpr std::size_t kPrefixBytes = 4;            // a message's length
        static constexpr std::size_t kAskBytes = 8;               // magic, version, the name's length
        static constexpr std::size_t kAnswerBytes = 7;            // magic, version, verdict
        static constexpr std::size_t kFirstBufferBytes = 4096;

        static sockaddr_un address(std::string_view path);
        static std::string errorText(int error);
        static void putLe16(std::byte* out, std::uint16_t value) noexcept;
        static void putLe32(std::byte* out, std::uint32_t value) noexcept;
        static std::uint16_t getLe16(const std::byte* in) noexcept;
        static std::uint32_t getLe32(const std::byte* in) noexcept;
        static bool hasMagic(const Connection& c) noexcept;

        void bindAndListen(std::string_view call);

        /// Non-blocking and closed on exec.
        static bool dontBlock(int fd);

        /// The same, with no SIGPIPE and the configured buffer.
        bool prepare(int fd) const;

        /// Passes until one leaves nothing to do.
        void passes(std::unique_lock<std::mutex>& lock);

        /// Have the transport's thread make a pass.
        void wake() noexcept;

        /// What the thread waits on, into pollSet_. Returns how long it may
        /// wait, in poll()'s milliseconds: -1 is until a socket has something.
        int fillPollSet();

        /// One round of everything: see "Driving it".
        void pass(std::unique_lock<std::mutex>& lock);

        /// An end whose handler or channel has been destroyed has closed.
        void sweep();

        /// The end leaves: its connection is closed by the pass, and it is told
        /// nothing more.
        void shutEnd(std::size_t end) noexcept;

        /// Close the connection. Its end, if it has one, is told onDown if it was
        /// up, and a connector's tries again after retryInterval.
        void drop(std::unique_lock<std::mutex>& lock, std::size_t connection);

        void acceptAll();
        void connectDue(std::unique_lock<std::mutex>& lock);
        void servicePreamble(std::unique_lock<std::mutex>& lock, std::size_t connection);
        void readAsk(std::unique_lock<std::mutex>& lock, std::size_t connection);
        void readAnswer(std::unique_lock<std::mutex>& lock, std::size_t connection);
        /// Write what waits, tell of room, notice a stall and read what has
        /// arrived. A read stops at a recv() that left the socket empty, which
        /// has not yet seen a peer that closed behind its last bytes; with
        /// `toTheEnd` it goes on until the socket says empty or closed.
        void serviceJoined(std::unique_lock<std::mutex>& lock, std::size_t connection, bool toTheEnd = false);

        /// A place in connections_ with no socket.
        std::size_t freeConnection();

        /// One recv(), after making room for `want` unread bytes.
        Read receive(Connection& c, std::size_t want);

        /// Write what waits in `out`. False: the socket failed.
        bool flush(Connection& c);

        /// A listener's half of the preamble.
        void answer(Connection& c, Verdict verdict);

        /// Call the end's handler, outside the lock. True if the call was made.
        bool tell(std::unique_lock<std::mutex>& lock, std::size_t end, std::uint64_t id, Tell what,
                  ByteSpan message = {});

        /// A handler threw on the transport's thread: say so, and close the
        /// end's connection.
        void failed(std::size_t end, std::uint64_t id, const std::exception_ptr& thrown);

        /// Log why an end is down, unless that is what was last logged for it.
        void note(End& end, spdlog::level::level_enum level, std::string reason) const;

        /// The same for a connection that belongs to no end.
        void noteStranger(std::string reason);

        const Role role_;
        const std::string path_;
        const Duration retry_;
        const Duration stall_;
        const std::size_t maxMessage_;
        const std::size_t sendBuffer_;
        const LocalSocketOptions::Drive drive_;

        std::mutex mu_;
        FileDescriptor lock_;       // a listener's hold on "<path>.lock"
        FileDescriptor listener_;
        bool bound_ = false;        // the socket file at path_ is this listener's
        std::vector<End> ends_;     // an index is an end's while it is open
        std::vector<std::unique_ptr<Connection>> connections_;
        Duration now_{0};
        std::uint64_t lastEndId_ = 0;
        bool stepping_ = false;
        bool dirty_ = false;        // an end opened or closed: the pass has more to do
        std::size_t calls_ = 0;
        std::string stranger_;      // what noteStranger() last logged
        Duration acceptAfter_{0};   // a listener that could not accept waits until then
        FileDescriptor wakeRead_;   // a pipe: a byte in it ends the thread's wait
        FileDescriptor wakeWrite_;
        bool woken_ = false;        // a byte is in the pipe
        bool stop_ = false;
        bool acceptable_ = true;    // the listener is worth an accept(): as Connection::readable
        std::vector<pollfd> pollSet_;   // the thread's alone
        std::vector<std::size_t> pollOwner_;   // for each of pollSet_, its place in connections_, or npos
    };

    explicit LocalSocketTransport(std::shared_ptr<Core> core) : core_(std::move(core)) {}

    static std::shared_ptr<LocalSocketTransport> make(Core::Role role, std::string_view path,
                                                      const LocalSocketOptions& options, std::string_view call);

    std::shared_ptr<Core> core_;
    std::thread thread_;   // Drive::Thread's; it shares core_
};

} // namespace dag::remote

#include "dag_remote_local_socket.inl"

#endif // sockets exist
